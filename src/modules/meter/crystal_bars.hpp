#pragma once
#include "modules/meter/meter_style.hpp"
#include <cmath>
#include <cstdint>
#include <map>
#include <tuple>
#include <vector>
#include <string>

namespace combat::meter::style {
// One surface per visible row. Repaint the liquid only during a transition;
// new samples retarget the current edge rather than restarting at zero.
class CrystalBars {
public:
    // Same eight hue families and preferred actor slots as the original meter.
    enum class Tint { tide, iris, coral, jade, ruby, azure, honey, moon, count };
    static constexpr unsigned hue_count=static_cast<unsigned>(Tint::count);
    static constexpr Tint hue(std::uint64_t id) {
        return static_cast<Tint>(id%hue_count);
    }
    using Key=std::tuple<std::int64_t,std::uint64_t,std::wstring>;
private:
    struct Light {
        float r,g,b;
        Light operator+(Light l) const {return {r+l.r,g+l.g,b+l.b};}
        Light operator*(float n) const {return {r*n,g*n,b*n};}
    };
    struct Spectrum {Light base,edge,glow;};
    static constexpr Spectrum colors[]{
        {{12,73,112}, {10,111,136},{86,248,252}},    // aquamarine
        {{87,39,145}, {93,64,170}, {202,171,255}},   // amethyst
        {{128,47,32},{176,78,42}, {255,173,113}},   // coral
        {{17,82,65}, {24,111,73}, {116,255,162}},   // jade
        {{115,28,73},{166,44,86}, {255,139,179}},   // ruby
        {{38,46,133},{31,83,169}, {114,193,255}},   // sapphire
        {{110,69,18},{146,100,24},{255,224,105}},   // amber
        {{61,63,100},{85,98,132}, {194,219,255}}    // moonstone
    };
    static_assert(std::size(colors)==hue_count);
    static float unit(float x) {return std::clamp(x,0.f,1.f);}
    static float flare(float x) {return 1.f/(1.f+x*x);}
    static std::uint32_t pixel(Light c,float alpha) {
        auto channel=[alpha](float v){return static_cast<unsigned>(std::clamp(v,0.f,255.f)*alpha+.5f);};
        return (channel(255)<<24)|(channel(c.r)<<16)|(channel(c.g)<<8)|channel(c.b);
    }

    // The specular rim hugs the outside of the glass, leaving the middle
    // darker for text. Distances along the moving front are in logical pixels.
    struct Surface {
        int width=0,height=0;
        float position=-1,energy=-1;
        Tint tint=Tint::iris;
        std::vector<std::uint32_t> pixels;
        void render(int w,int h,float scale,float ratio,Tint shade,float pulse,float direction,float seed) {
            if (w==width && h==height && shade==tint && ratio==position && pulse==energy) return;
            width=w;height=h;position=ratio;tint=shade;energy=pulse;
            pixels.resize(static_cast<size_t>(w)*h);
            const auto palette=colors[static_cast<int>(shade)];
            const Light white{255,255,255};
            const auto length=ratio*w;
            const float radius=std::min({scale*6.f,h*.5f,length*.5f});
            const float wave=direction*pulse;
            const int extent=std::min(w,static_cast<int>(length+scale*25)+1);
            // Precompute reflections once per column, not per pixel.
            struct Column { Light body; float ridge,facet,sheen,glint; };
            std::vector<Column> columns(extent);
            for (int x=0;x<extent;++x) {
                const auto dx=(x+.5f)/scale;
                const auto u=unit((x+.5f)/length);
                auto a=std::sin(dx*.038f+seed+wave);
                auto b=std::cos(dx*.076f+seed*1.7f-wave);
                auto c=std::sin(dx*.017f+seed*.3f);
                columns[x]={palette.base*(1-u)+palette.edge*u,
                    .74f+.07f*a+.055f*b+.035f*wave,.19f+.09f*c+.04f*b,
                    .5f+.5f*a*c,.5f+.5f*b};
            }
            for (int y=0;y<h;++y) {
                auto* out=pixels.data()+static_cast<size_t>(w)*y;
                const float v=(y+.5f)/h;
                const auto rim=std::min(y+.5f,h-y-.5f);
                const auto cut=std::max(0.f,radius-rim);
                const auto bevel=radius-std::sqrt(std::max(0.f,radius*radius-cut*cut));
                const auto bend=std::min(length*.22f,scale*(1.45f+2.3f*pulse));
                const auto edge=length-bevel-bend*(.5f+.5f*std::sin(v*6.28f+wave*2.4f-.9f));
                const auto vertical=1.f-v;
                const auto floor=flare(vertical*5.8f);
                const auto top=flare(v*8);
                const auto shine=flare((v-.085f)*17);
                const auto sparkle=flare((v-.15f-.12f*wave)*14);
                const auto lip=flare((v-.86f)*11);
                const auto band=flare((v-.52f)*3.9f);
                const auto edgeLight=flare((rim-.65f*scale)/scale);
                const auto sweep=(1-pulse)*61;
                const auto ray=(1-v)*18;
                for (int x=0;x<extent;++x) {
                    const float d=(edge-(x+.5f))/scale;
                    if (d*scale<-.5f) {
                        float halo=flare(d*.18f)*(.28f+pulse*.52f)*(.25f+sparkle+lip*.54f);
                        const auto dust=flare((d+3+sweep*.18f)*1.2f)*flare((v-.40f+wave*.27f)*27);
                        halo+=dust*pulse*.8f;
                        out[x]=pixel(palette.glow,halo*unit((w-x)/scale));
                        continue;
                    }
                    auto& col=columns[x];
                    auto crystal=col.body*(.74f+.26f*floor+.15f*col.sheen-.14f*band);
                    const auto lower=flare((v-col.ridge)*14.f);
                    const auto backlight=.14f*lower*col.glint+.25f*floor+.05f*col.sheen;
                    crystal=crystal+palette.glow*backlight;
                    // Reflected sky, narrow highlights and a second refracted ripple.
                    const float glass=unit((col.facet-v)*36.f)*(.11f+.105f*col.sheen);
                    const float caustic=flare((v-col.facet)*43.f)*(.10f+.16f*col.sheen);
                    const auto reflection=white*.43f+palette.glow*.57f;
                    crystal=crystal+reflection*(glass+.05f*top+.18f*shine*col.glint+.044f*lower+caustic);
                    const float side=(x+.5f-bevel)/scale;
                    const float bevelGlow=.23f*edgeLight+.26f*flare(side*1.25f);
                    const auto trail=pulse*flare((d-sweep-ray)*.20f);
                    const auto ripple=flare((d-4-ray*.36f-pulse*10)*.72f);
                    const auto softness=1.f-.70f*band;
                    crystal=crystal+palette.glow*(bevelGlow+softness*(.38f*flare(d*.16f)+.52f*trail+.12f*ripple));
                    const auto core=flare((d-.70f)*1.44f);
                    const auto star=sparkle*flare(d*.24f);
                    const auto flarePoint=flare((d-2.4f)*.8f)*lip;
                    crystal=crystal+white*(softness*.56f*core+star*(.82f+.6f*pulse)+.24f*flarePoint+.13f*edgeLight*col.sheen);
                    float alpha=unit(side*scale+.5f)*unit((w-x-.5f-bevel)+.5f);
                    const float glow=unit((.25f+pulse*.28f)*flare((v-.4f)*2.6f));
                    alpha*=glow+(1-glow)*unit(d*scale+.5f);
                    out[x]=pixel(crystal,alpha);
                }
                std::fill(out+extent,out+w,0u);
            }
        }
        void draw(HDC dc,const RECT& r) {
            Gdiplus::Bitmap layer(width,height,width*4,PixelFormat32bppPARGB,
                                  reinterpret_cast<BYTE*>(pixels.data()));
            Gdiplus::Graphics graphics(dc);
            graphics.DrawImage(&layer,static_cast<INT>(r.left),static_cast<INT>(r.top),width,height);
        }
    };
    struct Flow {
        Surface surface;
        float from=0,target=0;
        std::uint64_t value=0;
        ULONGLONG changed=0,seen=0;
        bool started=false;
        float strength=0;
        float progress(ULONGLONG now) const {
            return !started || now<changed?1.f:unit((now-changed)/460.f);
        }
        float position(ULONGLONG now) const {
            const auto t=1.f-progress(now);
            return target+(from-target)*t*t*t;
        }
    };
    std::map<Key,Flow> flows;
    ULONGLONG time=0,serial=0;
    bool active=false,allow_motion=true;
public:
    void clear() {flows.clear();}
    void begin(ULONGLONG now,bool enabled) {time=now; ++serial; active=false;allow_motion=enabled;}
    bool finish() {
        std::erase_if(flows,[&](const auto& p){return p.second.seen!=serial;});
        return active;
    }
    void draw(HDC dc,RECT r,double scale,Key key,std::uint64_t amount,std::uint64_t peak,Tint tint) {
        const int w=r.right-r.left,h=r.bottom-r.top;
        if (w<1 || h<1 || !peak) return;
        auto [at,fresh]=flows.try_emplace(key);
        auto& flow=at->second;
        flow.seen=serial;
        const auto target=unit(static_cast<float>(static_cast<double>(amount)/peak));
        if (fresh || target!=flow.target || amount!=flow.value) {
            flow.from=fresh?target:flow.position(time);
            flow.target=target;
            flow.value=amount;
            flow.changed=time;
            flow.started=!fresh && allow_motion;
            float distance=std::abs(flow.target-flow.from)*w/static_cast<float>(scale);
            // Do not flash the entire table for tiny changes in the leader's score.
            flow.strength=unit(distance/34.f+(target>=1.f?.28f:0.f));
        }
        const float progress=flow.progress(time);
        auto ratio=flow.position(time);
        if (ratio*w<.5f) return;
        if (progress<1.f) active=true;
        const auto pulse=(1.f-progress)*flow.strength;
        unsigned seed=static_cast<unsigned>(std::get<0>(key))%13;
        flow.surface.render(w,h,static_cast<float>(scale),ratio,tint,pulse,
                            flow.target>=flow.from?1.f:-1.f,seed*.65f);
        flow.surface.draw(dc,r);
    }
};
} // namespace combat::meter::style
