#include "modules/meter/combat_meter_ui.hpp"
#include "modules/meter/window_position.hpp"
#include "modules/meter/crystal_bars.hpp"
#include <shlobj.h>
#include <shellapi.h>
#include <propsys.h>
#include <propkey.h>
#include <propvarutil.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <utility>
#include <string>

namespace combat::meter {
namespace {
constexpr UINT baseline_dpi = 96;
constexpr UINT_PTR repaint_timer_id = 1;
constexpr UINT repaint_interval_ms = 100;
constexpr UINT_PTR motion_timer_id = 2;
constexpr UINT motion_interval_ms = 30;
constexpr DWORD message_poll_interval_ms = 10;

using namespace style;

// The VINC host also runs other modules. Scope taskbar grouping to this HWND,
// and remove the window property on WM_DESTROY while the handle is valid.
void set_meter_app_id(HWND hwnd,bool enabled) {
    IPropertyStore* store=nullptr;
    if (FAILED(SHGetPropertyStoreForWindow(hwnd,IID_PPV_ARGS(&store)))) return;
    constexpr PROPERTYKEY key=INIT_PKEY_AppUserModel_ID;
    PROPVARIANT id{};
    if (!enabled || SUCCEEDED(InitPropVariantFromString(L"MMDD.Community.CombatMeter",&id)))
        store->SetValue(key,id);
    PropVariantClear(&id);
    store->Release();
}

std::wstring display_name(const Row& row, bool demo) {
    const auto& name = row.name.empty() ?
        (row.current_display.empty() ? row.previously_seen : row.current_display) : row.name;
    if (!name.empty()) {
        auto character_count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(),
                                                   static_cast<int>(name.size()), nullptr, 0);
        if (character_count > 0) {
            std::wstring text(character_count, L'\0');
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(),
                                static_cast<int>(name.size()), text.data(), character_count);
            if (!row.name.empty()) return text;
            return (row.current_display.empty() ? L"曾見 " : L"現名 ") + text + L" · #" + std::to_wstring(row.actor);
        }
    }
    return (demo ? L"示範角色 " : L"角色 #") + std::to_wstring(row.actor);
}

struct Window {
    std::function<Snapshot()> snapshot;
    std::function<void()> reset;
    bool demo = false;
    std::stop_token stop;
    bool shell_ready = false;
    placement::WindowPosition position;
    Snapshot painted;
    bool menu_open = false;
    std::uint64_t shown_connection = 0;
    bool shield = false;
    CombatView theme = CombatView::effective;
    bool manual_theme = false;
    int offset = 0;
    bool skills = false;
    PersonalSession choice_session{};
    CharacterKey selected_self{}, last_person{};
    double scale = 1;
    HFONT body_font = nullptr;
    HFONT small_font = nullptr;
    HFONT heading_font = nullptr;
    HFONT metric_font = nullptr;
    HFONT number_font = nullptr;
    HFONT icon_font = nullptr;
    HFONT bold_font = nullptr;
    Shapes shapes{};
    BackBuffer buffer{};
    CrystalBars liquid;
    // A key keeps its hue if its rank moves. Reserve vacant colors before
    // repeating one, including when several actors have the same ID modulo 8.
    template<class Key>
    struct Palette {
        std::array<std::optional<Key>,CrystalBars::hue_count> owners{};
        // Keep overlapping rows on a scroll. Rows outside the first eight
        // visible positions cannot reserve slots needed by this viewport.
        template<class Item, class Id>
        void retain(const std::vector<Item>& rows,int first,int end,Id key) {
            const auto begin=rows.begin()+first;
            const auto last=begin+std::min(end-first,static_cast<int>(owners.size()));
            for (auto& owner:owners) {
                if (owner && std::none_of(begin,last,[&](const Item& row){return *owner==key(row);}))
                    owner.reset();
            }
        }
        CrystalBars::Tint pick(const Key& key,std::uint64_t preferred) {
            auto vacant=owners.size();
            for (size_t n=0;n<owners.size();++n) {
                const size_t i=(preferred+n)%owners.size();
                if (owners[i]==key) return CrystalBars::hue(i);
                if (vacant==owners.size() && !owners[i]) vacant=i;
            }
            if (vacant==owners.size()) return CrystalBars::hue(preferred);
            owners[vacant]=key;
            return CrystalBars::hue(vacant);
        }
    };
    using ActorKey=std::pair<std::int64_t,std::uint64_t>;
    static ActorKey actor_key(const Row& row) {return {row.actor,row.entity_key};}
    Palette<std::wstring> skill_colors;
    Snapshot ranked;
    bool animating=false,refresh_pending=true,engraved=false,reduce_motion=false;
    POINT pressed{-1,-1};
    POINT pointer{-1,-1};
    ULONGLONG moved_at = 0;
    bool info = false;
    std::wstring tip;
    RECT anchor{};

    int px(double logical_pixels) const {
        return static_cast<int>(std::round(logical_pixels * scale));
    }

    // Paint and hit testing share coordinates, including the custom title bar.
    RECT action(int width,int start,int length) const {
        return {width-px(start+length),px(11),width-px(start),px(41)};
    }
    RECT close_button(int width) const {return action(width,14,31);}
    RECT minimize_button(int width) const {return action(width,50,31);}
    RECT pin_button(int width) const {return action(width,86,31);}
    RECT reset_button(int width) const {return action(width,122,64);}
    RECT title_area(int width) const {
        return {px(16),px(demo?54:90),width*37/100,px(demo?109:145)};
    }
    RECT info_button(int height) const {return {px(12),height-px(31),px(37),height-px(6)};}
    RECT follow_button(int width,int height) const {
        return {width-px(97),height-px(31),width-px(12),height-px(6)};
    }
    bool over_pin(HWND hwnd) const {
        RECT bounds{};
        POINT point{};
        return GetClientRect(hwnd,&bounds) && GetCursorPos(&point) &&
               ScreenToClient(hwnd,&point) && inside(pin_button(bounds.right),point);
    }
    struct Tab {
        CombatView view;
        const wchar_t* label;
        std::vector<Row> Snapshot::* rows;
    };
    static constexpr Tab tabs[]{
        {CombatView::effective, L"有效傷害", &Snapshot::effective},
        {CombatView::boss,      L"首領",     &Snapshot::boss},
        {CombatView::enemy,     L"敵方傷害", &Snapshot::enemy},
        {CombatView::personal,  L"分析",     nullptr}
    };
    static constexpr int tab_count=static_cast<int>(std::size(tabs));
    std::array<Palette<ActorKey>,tab_count> actor_colors{};
    // The engine also reports raw diagnostic views. They have no public tab
    // and must never index the smaller per-tab palette.
    static int tab_index(CombatView page) {
        for (int i=0;i<tab_count;++i) if (tabs[i].view==page) return i;
        return 0;
    }
    static CombatView automatic(const Snapshot& state) {
        return state.auto_view==CombatView::enemy ? CombatView::enemy : CombatView::effective;
    }
    void select_page(CombatView page) {
        theme = tabs[tab_index(page)].view;
        shield = false;
        offset = 0;
        info=false;
        liquid.clear();
    }
    RECT tab(int width,int i) const {
        const int x=px(16),span=width-2*x;
        return {x+span*i/tab_count,px(53),x+span*(i+1)/tab_count,px(82)};
    }
    RECT person_button(int width) const {return {px(14),px(96),width-px(153),px(126)};}
    RECT detail_button(int width,bool by_skill) const {
        const int right=width-px(by_skill?14:82);
        return {right-px(65),px(96),right,px(126)};
    }
    static bool inside(RECT rect,POINT pt) {return PtInRect(&rect,pt)!=FALSE;}
    bool hot(RECT r) const {return inside(r,pointer);}
    bool interactive(int width,int height,POINT pt) const {
        if (inside(pin_button(width),pt) ||
            inside(reset_button(width),pt) || inside(close_button(width),pt) ||
            inside(minimize_button(width),pt) || inside(info_button(height),pt)) return true;
        if (demo) return inside(title_area(width),pt);
        if (inside(follow_button(width,height),pt)) return true;
        for (int i=0;i<tab_count;++i) if (inside(tab(width,i),pt)) return true;
        return theme==CombatView::personal && (inside(person_button(width),pt) ||
            inside(detail_button(width,true),pt) || inside(detail_button(width,false),pt));
    }
    void hint(RECT r,const std::wstring& text) {
        if (hot(r)) {tip=text;anchor=r;}
    }

    void select_person(HWND hwnd, POINT point) {
        if (menu_open) return;
        HMENU popup=CreatePopupMenu();
        if (!popup) return;
        const auto session=painted.personal_session;
        const auto connection=painted.connection;
        std::vector<CharacterKey> choices{{}};
        AppendMenuW(popup,MF_STRING|(!selected_self?MF_CHECKED:0),1,L"自動判斷");
        AppendMenuW(popup,MF_SEPARATOR,0,nullptr);
        for (const auto& [key,p]:painted.personal) {
            Row row; row.actor=p.actor; row.name=p.name;
            auto name=display_name(row,false);
            if (!row.name.empty()) name+=L" · #"+std::to_wstring(p.actor);
            for (std::size_t i=0;(i=name.find(L'&',i))!=name.npos;i+=2) name.insert(i,1,L'&');
            name+=p.own.count ? L"   "+std::to_wstring(p.own.count)+L" 筆" : L"   無本人飄字";
            choices.push_back(key);
            AppendMenuW(popup,MF_STRING|(selected_self==key?MF_CHECKED:0),choices.size(),name.c_str());
        }
        if (choices.size()==1) AppendMenuW(popup,MF_GRAYED,0,L"等待角色參與戰鬥");
        ClientToScreen(hwnd,&point);
        menu_open=true;
        const int choice=TrackPopupMenu(popup,TPM_RIGHTBUTTON|TPM_RETURNCMD|TPM_NONOTIFY,
                                        point.x,point.y,0,hwnd,nullptr);
        menu_open=false;
        DestroyMenu(popup);
        if (stop.stop_requested() || choice<=0 || static_cast<std::size_t>(choice)>choices.size()) return;
        const auto key=choices[choice-1];
        const auto fresh=snapshot();
        if (key && (fresh.personal_session!=session || fresh.connection!=connection ||
                    !fresh.personal.contains(key))) return;
        selected_self=key;
        choice_session=session;
        offset=0;
    }

    HFONT create_font(int size,int weight,const wchar_t* face=L"Microsoft JhengHei UI") const {
        return CreateFontW(-px(size),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,face);
    }
    void release_fonts() {
        for (auto font:{body_font,small_font,heading_font,metric_font,number_font,icon_font,bold_font})
            if (font) DeleteObject(font);
    }
    void fonts(UINT dpi) {
        scale=static_cast<double>(dpi)/baseline_dpi;
        liquid.clear();
        BOOL animations=TRUE;
        reduce_motion=SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION,0,&animations,0) && !animations;
        release_fonts();
        body_font=create_font(14,FW_NORMAL);
        small_font=create_font(12,FW_NORMAL);
        heading_font=create_font(17,FW_BOLD);
        bold_font=create_font(13,FW_BOLD);
        metric_font=create_font(24,FW_SEMIBOLD,L"Segoe UI");
        number_font=create_font(15,FW_SEMIBOLD,L"Segoe UI");
        icon_font=create_font(13,FW_NORMAL,L"Segoe MDL2 Assets");
    }
    ~Window() {release_fonts();}

    void label(HDC dc,const std::wstring& text,RECT r,COLORREF tint,HFONT font,UINT alignment=DT_LEFT) const {
        if (IsRectEmpty(&r)) return;
        SelectObject(dc,font);
        SetBkMode(dc,TRANSPARENT);
        if (engraved) {
            auto shade=r;
            OffsetRect(&shade,0,1);
            SetTextColor(dc,RGB(30,19,61));
            DrawTextW(dc,text.c_str(),-1,&shade,alignment|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
        }
        SetTextColor(dc,tint);
        DrawTextW(dc,text.c_str(),-1,&r,alignment|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
    }
    int measure(HDC dc,const std::wstring& text,HFONT font) const {
        SelectObject(dc,font);
        SIZE bounds{};
        GetTextExtentPoint32W(dc,text.c_str(),static_cast<int>(text.size()),&bounds);
        return bounds.cx;
    }
    void action_button(HDC dc,RECT r,const wchar_t* icon,const wchar_t* text,const wchar_t* help,
                       COLORREF bg=button,COLORREF fg=ink) {
        shapes.rect(dc,r,px(8),hot(r)?hover:bg);
        if (hot(r) && bg==lavender) fg=ink;
        auto glyph=r;
        if (*text) {
            glyph.left+=px(7);
            glyph.right=glyph.left+px(17);
            label(dc,text,{glyph.right,r.top,r.right-px(4),r.bottom},fg,bold_font,DT_CENTER);
        }
        label(dc,icon,glyph,fg,icon_font,DT_CENTER);
        hint(r,help);
    }

    static std::wstring number(double value) {
        std::wostringstream formatted;
        if (value >= 1e9) {
            formatted << std::fixed << std::setprecision(2) << value / 1e9 << L"B";
        } else if (value >= 1e6) {
            formatted << std::fixed << std::setprecision(2) << value / 1e6 << L"M";
        } else if (value >= 1e3) {
            formatted << std::fixed << std::setprecision(1) << value / 1e3 << L"K";
        } else {
            formatted << std::fixed << std::setprecision(0) << value;
        }
        return formatted.str();
    }

    static std::wstring percent(std::uint64_t part, std::uint64_t total) {
        if (!total) return L"—";
        std::wostringstream s;
        s<<std::fixed<<std::setprecision(1)<<(100.*part/total)<<L"%";
        return s.str();
    }
    static std::wstring skill_label(std::int32_t id) {
        // 20261217. Combine known variants only in the displayed breakdown.
        switch (id) {
        case 0: return L"未辨識技能";
        case 137964634: return L"基本攻擊";
        case 1643114883: return L"聖騎士變身";
        case 1101906820: return L"鞘擊";
        case 1337551662: case 889160001: return L"秘劍：鞘擊";
        case 131501758: case 33994886: case 878512248: return L"秘劍：疾風斬";
        case 1550293706: return L"看破";
        case 2068830623: return L"一閃";
        case 1144775654: return L"疾風架式";
        case 533915184: return L"鋼楔";
        case 1572885129: return L"快劍";
        case 449991098: case 153118608: return L"疾風斬";
        case 1923504536: case 758365993: return L"秘劍：鋼楔";
        case 513349233: return L"秘劍：落花";
        default: return L"#"+std::to_wstring(id);
        }
    }
    struct Breakdown {
        std::wstring label;
        std::uint64_t count, damage, crits=0, combos=0;
        CrystalBars::Tint tint=CrystalBars::Tint::iris;
    };
    std::vector<Breakdown> breakdown(const PersonalDamage& p) {
        std::vector<Breakdown> out;
        if (skills) {
            std::map<std::wstring,SkillAmount> merged;
            for (const auto& [id,a]:p.skills) {
                auto& v=merged[skill_label(id)];
                v.count+=a.count; v.damage+=a.damage;
                v.criticals+=a.criticals; v.rapids+=a.rapids;
            }
            for (const auto& [title,a]:merged)
                out.push_back({title,a.count,a.damage,a.criticals,a.rapids});
            std::stable_sort(out.begin(),out.end(),[](const auto& a,const auto& b){return a.damage>b.damage;});
        } else {
            static constexpr const wchar_t* names[]{
                L"暴擊",L"連擊",L"強擊",L"追擊",L"弱點",L"破防",L"基本攻擊",L"多段命中",
                L"追加命中",L"反擊",L"持續傷害"
            };
            static_assert(std::size(names)==trait_count);
            for (std::size_t i=0; i<trait_count; ++i) {
                const auto& v=p.traits[i];
                constexpr unsigned tones[]{1,0,2,3,4,5,6,7,1,0,2};
                static_assert(std::size(tones)==trait_count);
                out.push_back({names[i],v.count,v.damage,0,0,CrystalBars::hue(tones[i])});
            }
        }
        return out;
    }
    void header(HDC dc,HWND hwnd,int width,const Snapshot& s,bool live,bool idle) {
        shapes.emblem(dc,px(15),px(13),px(26));
        label(dc,L"戰鬥統計",{px(48),px(8),px(124),px(44)},ink,heading_font);
        const int limit=reset_button(width).left-px(6);
        if (limit>=px(168)) {
            const auto color=live?mint:idle?muted:lavender;
            shapes.rect(dc,{px(128),px(23),px(134),px(29)},px(3),color);
            label(dc,demo?L"示範":s.replay?L"重播":idle?L"待機":live?L"即時":L"已停止",
                  {px(139),px(10),limit,px(42)},color,small_font);
        }
        action_button(dc,reset_button(width),L"\uE72C",L"重置",L"重置所有分頁的統計  (R)");
        bool pinned=placement::pinned(hwnd);
        action_button(dc,pin_button(width),pinned?L"\uE840":L"\uE718",L"",
                      pinned?L"取消置頂  (P)":L"置頂  (P)",pinned?lavender:button,pinned?canvas:ink);
        action_button(dc,minimize_button(width),L"\uE921",L"",L"最小化");
        action_button(dc,close_button(width),L"\uE8BB",L"",L"關閉戰鬥統計");
    }
    void pages(HDC dc,int width,const Snapshot& state) {
        shapes.rect(dc,{px(13),px(50),width-px(13),px(85)},px(10),RGB(18,17,29));
        for (int i=0;i<tab_count;++i) {
            const auto& page=tabs[i];
            const auto r=tab(width,i);
            const bool selected=theme==page.view;
            if (selected || hot(r)) shapes.rect(dc,r,px(7),selected?lavender:hover);
            std::wstring title=page.label;
            if (page.rows) title+=L" "+std::to_wstring((state.*page.rows).size());
            HFONT font=selected?bold_font:body_font;
            if (measure(dc,title,font)>r.right-r.left-px(7)) font=small_font;
            label(dc,title,r,selected?canvas:hot(r)?ink:muted,font,DT_CENTER);
            hint(r,title+(selected && manual_theme?L" · 點選恢復自動分頁":L" · 點選固定此頁"));
        }
    }

    void metric(HDC dc,int x,int end,int y,const std::wstring& name,const std::wstring& value,
                COLORREF tint,bool toggle=false) {
        const int left=x+px(5);
        label(dc,name,{left,y,end,y+px(20)},toggle?lavender:muted,small_font);
        if (toggle) {
            auto marker=left+measure(dc,name,small_font)+px(4);
            label(dc,L"\uE8AB",{marker,y,marker+px(20),y+px(20)},lavender,icon_font,DT_CENTER);
        }
        auto font=measure(dc,value,metric_font)<=end-left?metric_font:number_font;
        label(dc,value,{left,y+px(17),end,y+px(48)},tint,font);
    }
    void empty_state(HDC dc,int width,int top,int bottom,const std::wstring& title,const std::wstring& detail) {
        if (bottom<=top) return;
        const int mid=(top+bottom)/2 + ((bottom-top)>px(112)?px(18):0);
        if (bottom-top>px(112)) {
            const int x=width/2;
            shapes.rect(dc,{x-px(22),mid-px(74),x+px(22),mid-px(30)},px(22),surface);
            shapes.emblem(dc,x-px(13),mid-px(65),px(26));
        }
        label(dc,title,{px(14),mid-px(23),width-px(14),mid},ink,body_font,DT_CENTER);
        label(dc,detail,{px(14),mid,width-px(14),mid+px(22)},muted,small_font,DT_CENTER);
    }
    void scrollbar(HDC dc,int width,int top,int bottom,int start,int end,int size) {
        if (size<=end-start || size<=0) return;
        int span=bottom-top;
        RECT rail{width-px(9),top,width-px(6),bottom};
        shapes.rect(dc,rail,px(2),surface);
        const int len=std::max(px(12),span*(end-start)/size);
        rail.top+=start*(span-len)/(size-(end-start));
        rail.bottom=rail.top+len;
        shapes.rect(dc,rail,px(2),lavender);
    }
    int footer_top(int height) const {return height-px(37);}
    void footer(HDC dc,int width,int height,const Snapshot& state,bool gap,
                const std::wstring& note,const std::wstring& detail) {
        const int top=footer_top(height);
        fill(dc,{px(15),top,width-px(15),top+1},separator);
        auto more=info_button(height);
        label(dc,gap?L"\uE7BA":L"\uE946",more,gap?peach:hot(more)?ink:lavender,icon_font,DT_CENTER);
        const auto mode=follow_button(width,height);
        RECT message{more.right+px(2),more.top,demo?width-px(15):mode.left-px(4),more.bottom};
        label(dc,note,message,gap?peach:muted,small_font);
        if (!demo) {
            if (hot(mode)) shapes.rect(dc,mode,px(7),hover);
            label(dc,manual_theme?L"\uE840":L"\uE895",{mode.left,mode.top,mode.left+px(24),mode.bottom},
                  lavender,icon_font,DT_CENTER);
            label(dc,manual_theme?L"固定分頁":L"自動分頁",
                  {mode.left+px(23),mode.top,mode.right,mode.bottom},lavender,small_font);
            hint(mode,manual_theme?L"恢復自動分頁":L"固定顯示目前分頁");
        }
        const auto help=RECT{more.left,more.top,message.right,more.bottom};
        if (info || hot(message)) {
            anchor=help;
            tip=note+L"\n"+detail;
            if (state.connection) tip+=L"\n連線 "+std::to_wstring(state.connection);
            if (state.segment) tip+=L"  ·  觀測區段 "+std::to_wstring(state.segment);
            if (state.boss_battle_in_progress)
                tip+=*state.boss_battle_in_progress?L"  ·  首領戰中":L"  ·  非首領戰";
            else if (theme==CombatView::boss) tip+=L"  ·  首領戰狀態未知";
        }
    }
    void tooltip(HDC dc,int width,int height) {
        if (tip.empty() || (!info && GetTickCount64()-moved_at<430)) return;
        const int margin=px(10),pad=px(11);
        RECT size{0,0,width-2*(pad+margin),0};
        SelectObject(dc,small_font);
        constexpr UINT flags=DT_WORDBREAK|DT_NOPREFIX;
        DrawTextW(dc,tip.c_str(),-1,&size,flags|DT_CALCRECT);
        const int w=std::min<int>(size.right+pad*2,width-margin*2);
        const int h=size.bottom+pad*2;
        const int x=std::clamp<int>(anchor.left,margin,width-margin-w);
        const int y=anchor.bottom+h+margin<height ? anchor.bottom+px(4) : std::max<int>(margin,anchor.top-h-px(4));
        RECT frame{x,y,x+w,y+h};
        shapes.rect(dc,frame,px(9),RGB(98,87,129));
        InflateRect(&frame,-1,-1);
        shapes.rect(dc,frame,px(8),RGB(40,37,57));
        InflateRect(&frame,1-pad,1-pad);
        SetTextColor(dc,ink);
        SetBkMode(dc,TRANSPARENT);
        DrawTextW(dc,tip.c_str(),-1,&frame,flags);
    }

    void crystal(HDC dc,RECT row,CrystalBars::Key key,std::uint64_t value,std::uint64_t total,CrystalBars::Tint tint) {
        if (shapes.enabled()) liquid.draw(dc,row,scale,std::move(key),value,total,tint);
        else if (total) {
            row.right=row.left+static_cast<int>((row.right-row.left)*(static_cast<double>(value)/total));
            fill(dc,row,RGB(69,59,115));
        }
    }
    void draw_personal(HDC dc,int width,int height,const Snapshot& state,bool idle) {
        const int edge=px(15),right=width-edge;
        // Keep a deliberate selection through a reset or handoff in this session.
        if (selected_self && state.personal_session.publisher && state.personal_session!=choice_session)
            selected_self={};
        auto choice=choose_personal(state.personal,selected_self);
        if (choice.key!=last_person) {last_person=choice.key;offset=0;liquid.clear();skill_colors={};}
        auto found=state.personal.find(choice.key);
        const auto* player=found==state.personal.end()?nullptr:&found->second;
        auto picker=person_button(width);
        shapes.rect(dc,picker,px(8),hot(picker)?hover:button);
        std::wstring title=choice.manual?L"等待已選角色":L"選擇我的角色";
        if (player) {
            Row row; row.actor=player->actor; row.name=player->name;
            title=(choice.manual?L"已選 · ":choice.summon?L"推定 · ":L"唯一有飄字 · ")+display_name(row,false);
        }
        label(dc,title,{picker.left+px(10),picker.top,picker.right-px(30),picker.bottom},ink,bold_font);
        label(dc,L"\uE70D",{picker.right-px(29),picker.top,picker.right-px(5),picker.bottom},lavender,icon_font,DT_CENTER);
        hint(picker,title+L" · 點選切換角色");
        for (bool by_skill:{false,true}) {
            auto r=detail_button(width,by_skill);
            const bool active=skills==by_skill;
            shapes.rect(dc,r,px(8),hot(r)?hover:active?RGB(67,55,98):surface);
            label(dc,by_skill?L"技能":L"特性",r,active?lavender:muted,bold_font,DT_CENTER);
        }
        const bool gap=state.incomplete || (player && player->incomplete);
        const auto bottom=footer_top(height);
        const auto info_line=skills?L"同名技能合併，無法對應的傷害列入未辨識技能":L"特性可重疊，出現率按本人的正傷害飄字筆數計算";
        const auto note=player?L"已含護盾 "+number(player->shield)+L"   ·   寵物另計 "+
            (player->pet.count?number(player->pet.damage):L"—"):std::wstring(L"只分析本人對怪物造成的傷害");
        footer(dc,width,height,state,gap,(gap?L"資料有缺口  ·  ":L"")+note,
               std::wstring(info_line)+L"\n個人統計採用原始飄字，請勿與有效傷害相加。");
        if (!player || !player->own.count) {
            auto message=idle?L"等待即時統計啟動":player?L"尚未收到這名角色的傷害飄字":
                choice.manual?L"等待已選角色參與戰鬥":state.personal.empty()?L"等待角色與傷害資料":L"請先選擇你的角色";
            empty_state(dc,width,px(126),bottom,message,L"只有命中紀錄時，無法計算傷害與暴擊率");
            return;
        }
        const auto& p=*player;
        const auto count=p.own.count,total=p.own.damage;
        label(dc,number(total)+L"  ·  "+std::to_wstring(count)+L" 筆",
              {edge+px(4),px(129),width*41/100,px(156)},ink,bold_font);
        label(dc,L"平均 "+number(static_cast<double>(total)/count)+L"     最高 "+number(p.peak),
              {width*41/100,px(129),right-px(4),px(156)},muted,small_font,DT_RIGHT);
        const bool compact=bottom<px(298);
        if (!compact) {
            constexpr COLORREF colors[]{lavender,mint,peach};
            constexpr const wchar_t* labels[]{L"暴擊率",L"連擊率",L"強擊率"};
            int span=width-2*edge+px(7);
            for(int i=0;i<3;++i) {
                int x=edge+span*i/3,end=edge+span*(i+1)/3-px(7);
                shapes.rect(dc,{x,px(161),end,px(208)},px(8),surface);
                label(dc,labels[i],{x+px(10),px(161),x+px(57),px(197)},ink,small_font);
                auto hits=p.traits[i].count;
                label(dc,percent(hits,count),{x+px(52),px(161),end-px(10),px(197)},colors[i],number_font,DT_RIGHT);
                RECT track{x+px(10),px(196),end-px(10),px(199)};
                shapes.rect(dc,track,px(2),separator);
                track.right=track.left+static_cast<int>((track.right-track.left)*static_cast<double>(hits)/count);
                shapes.rect(dc,track,px(2),colors[i]);
            }
        }
        auto rows=breakdown(p);
        const int top=px(compact?155:213),first=top+px(24),step=px(compact?23:28);
        const int page=std::max(1,(bottom-first-px(3))/step);
        const int size=static_cast<int>(rows.size());
        offset=std::clamp(offset,0,std::max(0,size-page));
        const int end=std::min(size,offset+page);
        if (skills) {
            skill_colors.retain(rows,offset,end,[](const Breakdown& row) -> const auto& {return row.label;});
            for (int i=offset;i<end;++i) {
                auto& row=rows[i];
                row.tint=skill_colors.pick(row.label,std::hash<std::wstring>{}(row.label));
            }
        }
        auto line=[&](int y,const Breakdown* row) {
            int base=y+(row?step-px(3):px(22));
            auto cell=[&](std::wstring s,int a,int b,UINT align=DT_RIGHT) {
                int x=edge+px(6),w=right-edge-px(12);
                label(dc,s,{x+w*a/100,y,x+w*b/100,base},row?ink:muted,small_font,align);
            };
            if (row) {
                RECT r{edge,y,right,base};
                shapes.rect(dc,r,px(5),hot(r)?button:RGB(33,33,48));
                crystal(dc,r,{skills?1:0,0,row->label},row->damage,total,row->tint);
                engraved=true;
                hint(r,row->label+L"  ·  "+std::to_wstring(row->damage)+L" 傷害");
            }
            cell(row?row->label:skills?L"技能":L"傷害特性",1,skills?26:31,DT_LEFT);
            cell(row?std::to_wstring(row->count):L"筆數",skills?26:31,skills?38:45);
            if (skills) {
                cell(row?percent(row->crits,row->count):L"暴擊率",38,51);
                cell(row?percent(row->combos,row->count):L"連擊率",51,64);
            } else cell(row?percent(row->count,count):L"出現率",45,64);
            cell(row?number(row->damage):L"傷害",65,83);
            cell(row?percent(row->damage,total):L"占比",84,99);
            engraved=false;
        };
        line(top,nullptr);
        for(int i=offset;i<end;++i) line(first+(i-offset)*step,&rows[i]);
        scrollbar(dc,width,first,first+step*page-px(3),offset,end,size);
    }

    static std::wstring observed(std::uint64_t samples,std::uint64_t amount) {
        return samples?number(static_cast<double>(amount)):L"—";
    }
    void summary(HDC dc,int width,const Snapshot& s,bool boss) {
        const int y=px(demo?58:94),a=width*37/100,b=width*69/100;
        fill(dc,{a,y+px(6),a+1,y+px(42)},separator);
        fill(dc,{b,y+px(6),b+1,y+px(42)},separator);
        if (boss) {
            auto seen=std::count_if(s.rows.begin(),s.rows.end(),[](const Row& row){return row.numbers!=0;});
            metric(dc,px(14),a-px(4),y,L"首領總命中",s.rows.empty()?L"—":std::to_wstring(s.boss_hits),ink);
            metric(dc,a+px(12),b-px(4),y,L"有飄字人數",s.rows.empty()?L"—":std::to_wstring(seen)+L" / "+std::to_wstring(s.rows.size()),mint);
            metric(dc,b+px(12),width-px(12),y,L"觀測傷害",observed(s.boss_numbers,s.boss_observed),lavender);
            return;
        }
        const bool toggle=demo;
        const auto heading=demo?(shield?L"護盾傷害":L"總傷害"):tabs[tab_index(theme)].label;
        auto bounds=title_area(width);
        if (toggle) {
            if (hot(bounds)) shapes.rect(dc,bounds,px(8),surface);
            hint(bounds,shield?L"切換為原始傷害":L"切換為護盾傷害");
        }
        bool timed=!s.rows.empty() && s.timed && s.seconds>0;
        metric(dc,px(14),a-px(4),y,heading,s.rows.empty()?L"—":number(shield?s.shield:s.total),ink,toggle);
        metric(dc,a+px(12),b-px(4),y,shield?L"原始傷害":L"合計 DPS",
               shield?observed(s.rows.size(),s.total):timed?number(s.total/s.seconds):L"—",mint);
        std::wostringstream duration;
        if (timed) {
            const auto tenths=std::llround(s.seconds*10);
            duration<<std::setfill(L'0')<<std::setw(2)<<tenths/600<<L":"<<std::setw(2)<<tenths/10%60<<L"."<<tenths%10;
        }
        metric(dc,b+px(12),width-px(12),y,L"統計時間",timed?duration.str():L"—",lavender);
    }

    void draw_ranking(HDC dc,int width,int height,const Snapshot& s,bool idle,bool boss) {
        summary(dc,width,s,boss);
        auto rows=s.rows;
        if (shield) {
            std::sort(rows.begin(),rows.end(),[](auto& a,auto& b) {
                return a.shield!=b.shield?a.shield>b.shield:a.actor<b.actor;
            });
        }
        const int edge=px(15),right=width-edge;
        const int top=px(demo?110:146),first=top+px(23),bottom=footer_top(height);
        const int available=bottom-first-px(2);
        if (rows.empty()) {
            const bool pending=!demo && theme==CombatView::effective && (!painted.rows.empty() || s.boss_hits);
            const auto title=idle?L"尚未開始即時統計":boss?L"等待首領命中":
                pending?L"尚未確認有效傷害":L"等待戰鬥資料";
            const auto note=idle?L"等待 Open-VINC 訊息來源":
                boss?L"收到玩家或寵物的首領命中紀錄後，將依命中次數排序":
                theme==CombatView::effective && s.boss_hits && !s.boss_numbers?L"目前只有首領命中紀錄，可先查看「首領」":
                theme==CombatView::enemy?L"收到可確認的怪物傷害後，排行會自動更新":
                pending && !painted.personal.empty()?L"等待核對扣血，可先到「分析」查看個人傷害":
                pending?L"已收到傷害事件，等待確認角色與實際扣血":
                L"收到有效傷害後，排行會自動更新";
            empty_state(dc,width,top,bottom,title,note);
            return;
        }

        const int size=static_cast<int>(rows.size()),goal=std::min(size,8);
        const int pets=static_cast<int>(std::count_if(rows.begin(),rows.end(),[](const Row& row){return row.includes_pet;}));
        const bool details=pets && available>=goal*px(29)+std::min(pets,goal)*px(13);
        const int extra=details?px(13):0;
        const int step=std::clamp((available-std::min(pets,goal)*extra)/goal,px(29),px(36));
        const auto stride=[&](int index){return step+(rows[index].includes_pet?extra:0);};
        // Clamp against the last full screen, also with variable-height pet rows.
        int start=size,used=0;
        while (start>0 && used+stride(start-1)<=available) used+=stride(--start);
        offset=std::clamp(offset,0,std::max(0,std::min(size-1,start)));
        int end=offset,space=0;
        while (end<size && space+stride(end)<=available) space+=stride(end++);
        if (end==offset) return;

        const int name_x=edge+px(35);
        const int value_right=right-px(10);
        const int share_x=value_right-px(62),dps_x=share_x-px(79);
        const int left=boss?width*36/100:shield?share_x-px(103):dps_x-px(82);
        auto columns=[&](int y,int base,const Row* entry) {
            const auto column=[&](const std::wstring& value,int x,int to,COLORREF text=ink) {
                const auto font=entry && measure(dc,value,number_font)<=to-x-px(3)?number_font:small_font;
                label(dc,value,{x+px(2),y,to,base},entry?text:muted,font,DT_RIGHT);
            };
            if (boss) {
                const int span=value_right-left;
                const int x1=left+span*21/100,x2=left+span*45/100,x3=left+span*66/100;
                column(entry?std::to_wstring(entry->hits):L"總命中",left,x1);
                column(entry?std::to_wstring(entry->pet_hits):L"寵物命中",x1,x2);
                column(entry?std::to_wstring(entry->numbers):L"飄字數",x2,x3);
                column(entry?observed(entry->numbers,entry->damage):L"觀測傷害",x3,value_right);
            } else {
                column(entry?number(shield?entry->shield:entry->damage):shield?L"護盾傷害":L"傷害",left,shield?share_x:dps_x);
                if (!shield) column(entry?(s.timed?number(entry->dps):L"—"):L"DPS",dps_x,share_x);
                column(entry?percent(shield?entry->shield:entry->damage,shield?s.shield:s.total):L"占比",share_x,value_right);
            }
        };
        label(dc,L"#",{edge,top,name_x,first},muted,small_font,DT_CENTER);
        label(dc,theme==CombatView::enemy?L"傷害來源":L"角色",
              {name_x,top,left,first},muted,small_font);
        columns(top,first,nullptr);
        auto amount=[&](const Row& r){return boss?r.hits:shield?r.shield:r.damage;};
        const auto peak=amount(rows.front());
        auto& actors=actor_colors[tab_index(theme)];
        actors.retain(rows,offset,end,actor_key);
        int y=first;
        for (int i=offset;i<end;++i) {
            const auto& entry=rows[i];
            const auto value=amount(entry);
            const int base=y+step-px(4);
            RECT row{edge,y,right,y+stride(i)-px(4)};
            shapes.rect(dc,row,px(6),hot(row)?button:RGB(33,33,49));
            crystal(dc,row,{entry.actor,entry.entity_key,{}},value,peak,actors.pick(actor_key(entry),static_cast<std::uint64_t>(entry.actor)));
            engraved=true;
            const auto rank=i==0?RGB(255,224,153):i==1?RGB(221,226,252):i==2?RGB(245,182,158):muted;
            label(dc,std::to_wstring(i+1),{edge,y,name_x,base},rank,number_font,DT_CENTER);
            const auto name=display_name(entry,demo);
            const bool pet_tag=entry.includes_pet && !details;
            label(dc,name,{name_x,y,left-px(pet_tag?27:4),base},ink,body_font);
            columns(y,base,&entry);
            std::wstring pet_detail;
            if (entry.includes_pet) {
                Row pet;
                pet.name=entry.pet_name;
                pet_detail=boss?L"寵物觀測 "+observed(entry.pet_numbers,entry.pet_damage):
                    L"含寵物 "+number(shield?entry.pet_shield:entry.pet_damage);
                if (!pet.name.empty()) pet_detail+=L"  ·  "+display_name(pet,false);
                if (details) label(dc,pet_detail,{name_x,base-px(6),right-px(7),row.bottom-px(3)},RGB(228,226,252),small_font);
                else label(dc,L"寵",{left-px(26),y,left,base},mint,small_font,DT_CENTER);
            }
            if (hot(row)) {
                auto value_label=boss?std::to_wstring(value)+L" 次命中":
                    std::to_wstring(value)+(shield?L" 護盾傷害":L" 傷害");
                hint(row,name+L"   ·   "+value_label+(pet_detail.empty()?L"":L"\n"+pet_detail));
            }
            engraved=false;
            y+=stride(i);
        }
        scrollbar(dc,width,first,bottom-px(5),offset,end,size);
    }

    std::wstring quality_label(const Snapshot& state,bool boss) const {
        std::wstring quality = demo ? L"合成事件 · 不區分敵我" :
            boss ? L"按命中排序 · 已併入寵物 · 傷害僅供觀察" :
            theme==CombatView::effective ? L"推算實際扣血 · 含寵物 · 不含護盾與溢出傷害" :
            L"已辨識怪物打向玩家與寵物的有效扣血";
        if(theme==CombatView::enemy && state.unassigned && state.unassigned==state.missing_enemy_health)
            quality=L"另有 "+std::to_wstring(state.unassigned)+L" 組命中無扣血紀錄，未列入敵方傷害";
        else if(!demo && !boss && state.unassigned)
            quality=L"未分配 "+std::to_wstring(state.unassigned)+L" 組 · 只計可確認的有效扣血";
        if (state.incomplete && (boss || demo || !state.unassigned || state.capture_gap || state.damage_gap || state.metadata_gap)) {
            quality = L"資料缺口 · ";
            if (state.capture_gap) quality += L"擷取來源 ";
            if (state.damage_gap) quality += L"傷害事件 ";
            if (state.metadata_gap) quality += L"角色資料 ";
            if (state.label_capacity) quality += L"名稱容量 ";
            if (state.last_gap_topic) {
                if (state.last_gap_topic==170091 || state.last_gap_topic==170957) quality += L"名稱 ";
                quality += L"GC " + std::to_wstring(state.last_gap_topic) + L" ";
            } else if (!state.capture_gap && !state.damage_gap && !state.metadata_gap && !state.label_capacity)
                quality += L"統計資料 ";
            quality += L"· 僅供觀察";
        }
        return quality;
    }

    void paint(HWND hwnd,HDC destination_dc,ULONGLONG now=GetTickCount64(),bool refresh=true) {
        RECT area{};
        GetClientRect(hwnd,&area);
        const int width=area.right,height=area.bottom;
        if (width<=0 || height<=0) return;
        auto dc=buffer.get(destination_dc,width,height);
        if (!dc) return;
        auto previous_font=GetCurrentObject(dc,OBJ_FONT);
        tip.clear();
        shapes.backdrop(dc,area);
        // Additional animation frames must not pull more snapshots or re-rank the data.
        if (refresh) {
            auto next=snapshot();
            if (next.connection!=painted.connection || next.segment!=painted.segment ||
                next.personal_session!=painted.personal_session) liquid.clear();
            painted=std::move(next);
            if (!demo && !manual_theme && !menu_open && theme!=automatic(painted)) select_page(automatic(painted));
            ranked=demo?painted:ranking(painted,theme);
        }
        liquid.begin(now,!reduce_motion);
        const auto& state=ranked;
        if (shown_connection!=state.connection) {
            shown_connection=state.connection;
            actor_colors={};
            skill_colors={};
            offset=0;
        }
        const bool live=!demo && state.listening && !state.replay;
        const bool idle=!demo && !state.replay && !state.listening && !state.connection;
        const bool boss=!demo && theme==CombatView::boss;
        header(dc,hwnd,width,state,live,idle);
        if (!demo) pages(dc,width,painted);
        if (!demo && theme==CombatView::personal) {
            draw_personal(dc,width,height,state,idle);
        } else {
            draw_ranking(dc,width,height,state,idle,boss);
            auto quality=quality_label(state,boss);
            std::wstring detail=boss?L"首領與機關依命中排序，— 表示未觀測。勿加到有效傷害。":
                demo?L"點左上方數字切換傷害與護盾。DPS 採首末事件間隔。":
                L"DPS 採雙方首末有效命中間隔。只計入可確認的實際扣血。";
            if (std::any_of(state.rows.begin(),state.rows.end(),[](const Row& r){return r.name.empty() && r.current_display.empty();}))
                detail+=L"\n尚未確認名稱的角色以編號顯示。重置會保留已知名稱。";
            footer(dc,width,height,state,state.incomplete,quality,detail);
        }
        animating=liquid.finish() && !reduce_motion;
        tooltip(dc,width,height);
        BitBlt(destination_dc,0,0,width,height,dc,0,0,SRCCOPY);
        SelectObject(dc,previous_font);
    }
};

LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* view = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        view = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(view));
    }
    if (!view) {
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    switch (message) {
        case WM_NCCALCSIZE:
            // Keep the normal resizable window and system commands. Only
            // replace the non-client frame. Maximized windows still fit the work area.
            if (wparam && IsZoomed(hwnd)) {
                auto& r=reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam)->rgrc[0];
                MONITORINFO monitor{sizeof(MONITORINFO)};
                if (GetMonitorInfoW(MonitorFromRect(&r,MONITOR_DEFAULTTONEAREST),&monitor))
                    r=monitor.rcWork;
            }
            return 0;
        case WM_NCHITTEST: {
            POINT pt{static_cast<short>(LOWORD(lparam)),static_cast<short>(HIWORD(lparam))};
            ScreenToClient(hwnd,&pt);
            RECT bounds{};
            GetClientRect(hwnd,&bounds);
            const int w=bounds.right,h=bounds.bottom;
            if (!IsZoomed(hwnd)) {
                const int border=view->px(6);
                bool left=pt.x<border,right=pt.x>=w-border;
                if (pt.y<border) return left?HTTOPLEFT:right?HTTOPRIGHT:HTTOP;
                if (pt.y>=h-border) return left?HTBOTTOMLEFT:right?HTBOTTOMRIGHT:HTBOTTOM;
                if (left || right) return left?HTLEFT:HTRIGHT;
            }
            if (pt.y<view->px(48) && !view->interactive(w,h,pt)) return HTCAPTION;
            return HTCLIENT;
        }
        case WM_MOUSEMOVE: {
            if (view->pointer.x<0) {
                TRACKMOUSEEVENT leave{sizeof(TRACKMOUSEEVENT),TME_LEAVE,hwnd,0};
                TrackMouseEvent(&leave);
            }
            view->pointer={static_cast<short>(LOWORD(lparam)),static_cast<short>(HIWORD(lparam))};
            view->moved_at=GetTickCount64();
            return 0;
        }
        case WM_MOUSELEAVE:
            view->pointer={-1,-1};
            InvalidateRect(hwnd,nullptr,FALSE);
            return 0;

        case WM_PAINT: {
            PAINTSTRUCT paint_state;
            auto dc = BeginPaint(hwnd, &paint_state);
            const bool was_moving=view->animating;
            view->paint(hwnd,dc,GetTickCount64(),std::exchange(view->refresh_pending,false));
            if (view->animating && !was_moving)
                SetTimer(hwnd,motion_timer_id,motion_interval_ms,nullptr);
            if (!view->animating && was_moving) KillTimer(hwnd,motion_timer_id);
            EndPaint(hwnd, &paint_state);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_MOVE:
            view->position.remember(hwnd);
            break;
        case WM_EXITSIZEMOVE:
            view->position.remember(hwnd);
            view->position.save();
            break;
        case WM_TIMER:
            if (wparam==motion_timer_id) {
                if (!IsIconic(hwnd)) InvalidateRect(hwnd,nullptr,FALSE);
                else {
                    KillTimer(hwnd,motion_timer_id);
                    view->animating=false;
                }
                return 0;
            }
            view->refresh_pending=true;
            if (view->menu_open && view->stop.stop_requested()) EndMenu();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_GETMINMAXINFO: {
            auto* minimum_size = reinterpret_cast<MINMAXINFO*>(lparam);
            minimum_size->ptMinTrackSize = {view->px(430), view->px(310)};
            return 0;
        }
        case WM_SETTINGCHANGE:
            if (wparam==SPI_SETCLIENTAREAANIMATION) view->fonts(GetDpiForWindow(hwnd));
            break;
        case WM_DPICHANGED: {
            view->fonts(HIWORD(wparam));
            view->shapes.set_window_icons(hwnd,HIWORD(wparam));
            auto* bounds = reinterpret_cast<RECT*>(lparam);
            SetWindowPos(hwnd, nullptr, bounds->left, bounds->top, bounds->right - bounds->left,
                         bounds->bottom - bounds->top, SWP_NOZORDER | SWP_NOACTIVATE);
            view->position.remember(hwnd);
            return 0;
        }
        case WM_MOUSEACTIVATE:
            if (LOWORD(lparam) == HTCLIENT && view->over_pin(hwnd)) {
                return MA_NOACTIVATE;
            }
            break;
        case WM_SETCURSOR: {
            RECT area{};
            POINT point{};
            if (LOWORD(lparam)==HTCLIENT && GetCursorPos(&point) && ScreenToClient(hwnd,&point) &&
                GetClientRect(hwnd,&area) && view->interactive(area.right,area.bottom,point)) {
                SetCursor(LoadCursorW(nullptr,MAKEINTRESOURCEW(32649)));
                return TRUE;
            }
            break;
        }
        case WM_MOUSEWHEEL:
            view->offset -= static_cast<short>(HIWORD(wparam)) / WHEEL_DELTA;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_LBUTTONDOWN:
            view->pressed={static_cast<short>(LOWORD(lparam)),static_cast<short>(HIWORD(lparam))};
            return 0;
        case WM_CANCELMODE:
        case WM_CAPTURECHANGED:
            view->pressed={-1,-1};
            break;
        case WM_LBUTTONUP: {
            RECT bounds;
            GetClientRect(hwnd, &bounds);
            const int x = LOWORD(lparam);
            const int y = HIWORD(lparam);
            const auto down=std::exchange(view->pressed,POINT{-1,-1});
            const auto clicked=[&](RECT r){return view->inside(r,down) && view->inside(r,{x,y});};
            view->refresh_pending=true;
            const auto pin = view->pin_button(bounds.right);
            if (clicked(pin)) {
                view->position.toggle_pin(hwnd);
                InvalidateRect(hwnd, &pin, FALSE);
                return 0;
            }
            if (clicked(view->close_button(bounds.right))) {
                PostMessageW(hwnd,WM_CLOSE,0,0);
                return 0;
            }
            if (clicked(view->minimize_button(bounds.right))) {
                PostMessageW(hwnd,WM_SYSCOMMAND,SC_MINIMIZE,0);
                return 0;
            }
            if (clicked(view->info_button(bounds.bottom))) {
                view->info=!view->info;
                InvalidateRect(hwnd,nullptr,FALSE);
                return 0;
            }
            view->info=false;
            const auto state = view->snapshot();
            if (!view->demo && clicked(view->follow_button(bounds.right,bounds.bottom))) {
                view->manual_theme=!view->manual_theme;
                if (!view->manual_theme) view->select_page(Window::automatic(state));
                InvalidateRect(hwnd,nullptr,FALSE);
                return 0;
            }

            if (!view->demo) {
                for (int i=0; i<Window::tab_count; ++i) {
                    const auto tab = view->tab(bounds.right,i);
                    if (!clicked(tab)) continue;
                    // A pinned page never pins the connection. Click it again to unpin.
                    view->manual_theme = !view->manual_theme || view->theme != Window::tabs[i].view;
                    view->select_page(view->manual_theme ? Window::tabs[i].view : Window::automatic(state));
                    InvalidateRect(hwnd,nullptr,FALSE);
                    return 0;
                }
            }
            if (!view->demo && view->theme==CombatView::personal) {
                const auto who=view->person_button(bounds.right);
                if (clicked(who)) {
                    view->select_person(hwnd,{x,y});
                    InvalidateRect(hwnd,nullptr,FALSE);
                    return 0;
                }
                for (bool skills:{false,true}) {
                    const auto button=view->detail_button(bounds.right,skills);
                    if (clicked(button)) {
                        view->skills=skills;
                        view->offset=0;
                        InvalidateRect(hwnd,nullptr,FALSE);
                        return 0;
                    }
                }
            }
            const bool reset = clicked(view->reset_button(bounds.right));
            if (reset || (view->demo && clicked(view->title_area(bounds.right)))) {
                view->liquid.clear();
                if (reset) view->reset();
                else view->shield = !view->shield;
                view->offset = 0;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_KEYDOWN:
            if (wparam==VK_ESCAPE) view->info=false;
            else if (wparam == 'P' && !(lparam & (1L << 30)) &&
                GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_SHIFT) >= 0) {
                view->position.toggle_pin(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (wparam == 'R') {
                view->refresh_pending=true;
                view->liquid.clear();
                view->offset = 0;
                view->reset();
            }
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd,motion_timer_id);
            KillTimer(hwnd,repaint_timer_id);
            if (view->shell_ready) set_meter_app_id(hwnd,false);
            view->position.save();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

WNDCLASSW make_meter_window_class(HINSTANCE instance, const wchar_t* name) {
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpfnWndProc = procedure;
    cls.lpszClassName = name;
    cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    return cls;
}

// The HWND stores &view; run_window() keeps that object alive until window teardown.
HWND create_meter_window(HINSTANCE instance, const wchar_t* name, bool demo, Window& view, RECT work) {
    // Create hidden on the target monitor so GetDpiForWindow measures it
    // before applying the normal size and remembered position together.
    const int left = IsRectEmpty(&work) ? CW_USEDEFAULT : work.left;
    const int top = IsRectEmpty(&work) ? CW_USEDEFAULT : work.top;
    return CreateWindowExW(WS_EX_APPWINDOW, name,
                           demo ? L"MMDD · 戰鬥統計（開源版） [合成示範]" : L"MMDD · 戰鬥統計（開源版）",
                           WS_OVERLAPPEDWINDOW, left, top, 520, 440, nullptr,
                           nullptr, instance, &view);
}
} // namespace

// All HWND/GDI/message operations stay on this UI thread; the module owns statistics.
void run_window(std::stop_token stop, std::function<Snapshot()> snapshot,
                std::function<void()> reset, bool demo,
                std::promise<bool> ready, std::function<void()> closed) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Window view{std::move(snapshot), std::move(reset), demo, stop};
    view.fonts(baseline_dpi);
    const auto instance = GetModuleHandleW(nullptr);
    const wchar_t* name = L"MMDD.Community.CombatMeter.Window";
    auto cls = make_meter_window_class(instance, name);
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        ready.set_value(false);
        return;
    }
    RECT work{};
    wchar_t local[MAX_PATH]{};
    if (SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, local) == S_OK) {
        // The module sets replay from --offline even before its first event.
        work = view.position.load(local, demo, view.snapshot().replay);
    }
    auto hwnd = create_meter_window(instance, name, demo, view, work);
    if (!hwnd) {
        ready.set_value(false);
        return;
    }
    const auto dpi = GetDpiForWindow(hwnd);
    view.fonts(dpi);
    view.shapes.set_window_icons(hwnd,dpi);
    view.shell_ready=SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED));
    if (view.shell_ready) set_meter_app_id(hwnd,true);
    // DWM provides antialiased corners and shadow on supported Windows versions.
    constexpr DWORD corners=2; // DWMWCP_ROUND
    constexpr COLORREF rim=RGB(81,72,103);
    DwmSetWindowAttribute(hwnd,33,&corners,sizeof(corners));
    DwmSetWindowAttribute(hwnd,34,&rim,sizeof(rim));
    const int width=view.px(520),height=view.px(474);
    const auto saved = view.position.restore(work, dpi, width, height);
    const auto point = saved.value_or(POINT{});
    SetWindowPos(hwnd, nullptr, point.x, point.y, width, height,
                 SWP_NOZORDER | SWP_NOACTIVATE | (saved ? 0 : SWP_NOMOVE));
    view.position.start(hwnd);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    SetTimer(hwnd, repaint_timer_id, repaint_interval_ms, nullptr);
    ready.set_value(true);
    bool quit = false;
    MSG message;
    while (!stop.stop_requested() && !quit) {
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                quit = true;
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        Sleep(message_poll_interval_ms);
    }
    if (IsWindow(hwnd)) {
        DestroyWindow(hwnd);
    }
    UnregisterClassW(name, instance);
    if (view.shell_ready) CoUninitialize();
    closed();
}
} // namespace combat::meter
