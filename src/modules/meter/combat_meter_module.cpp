#include "modules/meter/command_catalog.hpp"
#include "modules/meter/module_health.hpp"
#include "modules/meter/meter_topics.hpp"
#include "modules/meter/typed_meter.hpp"
#include "modules/meter/meter_status.hpp"
#include "modules/meter/combat_meter_ui.hpp"
#include <vinc/vinc.hpp>
#include <windows.h>
#include <memory>
#include <stdexcept>
#include <atomic>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <optional>
#include <thread>
#include <tuple>
#include <utility>

namespace {
using combat::meter_topics::ids;
using combat::meter_topics::Topic;
template<std::uint32_t Id>
using Subscription = vinc::message_bus::Subscriber<typename Topic<Id>::Message>;

template<std::size_t... I>
auto make_subscriptions(std::index_sequence<I...>) {
    return std::tuple<std::optional<Subscription<ids[I]>>...>{};
}
using MeterInputs = decltype(make_subscriptions(std::make_index_sequence<ids.size()>{}));

// Lossless wire text stays unchanged. Invalid/oversize/control-filled display
// text is anonymous; names are not proof of a player, party, or unique entity.
template<class Text> std::string display_text(const Text& text) {
    if (text.has_odd_byte.get() || text.units.size() > 128) {
        return {};
    }
    std::wstring wide;
    for (std::size_t i = 0; i < text.units.size(); ++i) {
        const auto unit = static_cast<wchar_t>(text.units[i]);
        if (!unit && i + 1 == text.units.size()) break;
        if (unit < 32 || (unit >= 0x7f && unit <= 0x9f)) {
            return {};
        }
        wide.push_back(unit);
    }
    if (wide.empty()) {
        return {};
    }
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(),
        static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (!count) {
        return {};
    }
    std::string result(count, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(),
        static_cast<int>(wide.size()), result.data(), count, nullptr, nullptr);
    return result;
}

class CombatMeter final : public vinc::BaseModule<vinc::RunMode::Manual> {
    combat::meter::TypedMeter meter_;
    std::mutex mutex_;
    std::jthread window_;
    combat::meter::MeterStatus status_;
    MeterInputs inputs_;
    std::uint64_t received_ = 0;
    std::uint64_t damaged_ = 0;
    // Delivery totals, like received_, include all targets and survive UI reset.
    std::array<std::uint64_t,5> health_variant_received_{};
    std::uint64_t health_max_received_=0, boss_battle_received_=0;
    std::uint64_t oversized_ = 0;
    bool offline_ = false;
    bool listening_ = true;
    bool source_gap_ = false;
    using Health = combat::ModuleHealth;
    Health module_health_;
    bool delivery_gap_ = false;
    bool received_since_reset_ = false;
    void delivery_gap() {
        delivery_gap_ = true;
    }
    void reset_view() {
        received_since_reset_ = false;
        meter_.reset();
        delivery_gap_ = false;
        source_gap_ = false;
    }

    template<class Bytes> static std::int64_t health(const Bytes& bytes) {
        if(bytes.size()!=8)return -1;
        std::uint64_t value=0;
        for(unsigned i=0;i<8;++i)value|=static_cast<std::uint64_t>(bytes[i])<<(i*8);
        return value>=INT64_MAX?-1:static_cast<std::int64_t>(value);
    }
    template<std::uint32_t Id> void receive(const typename Topic<Id>::Message& message) {
        std::lock_guard lock(mutex_);
        ++received_;
        try {
            const auto& data = message.data();
            const auto& origin = data.origin.data();
            const auto& source = origin.source.data();
            if (!Topic<Id>::matches(message) ||
                !source.sequence.get() || !origin.wire_sequence.get()) {
                throw std::runtime_error("typed_envelope_identity");
            }
            const combat::meter::SourceScope scope{origin.raw_publisher_instance.get(),
                source.capture_session.get(), source.connection.get(),
                source.replay.get(), source.time_basis.get()};
            const auto previous = meter_.discontinuities();
            if (!meter_.accept(Id, message.publisher_instance(), message.get_topic_count(),
                               data.sequence.get(), scope, origin.wire_sequence.get())) {
                delivery_gap();
                return;
            }
            received_since_reset_ = true;
            if (meter_.discontinuities() != previous) delivery_gap();
            const auto& payload = data.payload.data();
            using E=combat::meter::EffectiveMeter;
            auto push=[&](E::Event event) {
                event.time=source.observed_time_ns.get();
                meter_.observe(scope,origin.wire_sequence.get(),std::move(event));
            };
            if constexpr (Id==20138 || Id==20328) {
                push({Id==20138?E::Begin:E::End});
            } else if constexpr (Id==20053 || Id==20539) {
                // An explicit transfer or non-character appearance ends
                // any stale raw player label for the same object.
                meter_.automaton(scope, source.sequence.get(), payload.object_id.get(),
                    payload.previous_id.get(), payload.actor_type.get(), payload.owner_id.get());
                E::Event actor{E::Actor,payload.object_id.get(),payload.owner_id.get(),payload.health.get(),
                               payload.previous_id.get(),payload.actor_type.get(),payload.display_name.str(),0,payload.boss.get()};
                actor.max_hp=payload.maximum_health.get();
                actor.sheet=payload.sheet_id.get();
                push(std::move(actor));
            } else if constexpr (Id==170158) {
                ++health_max_received_;
                push({E::HealthMax,0,payload.channel_object_id.get(),payload.health_max.get()});
            } else if constexpr (Id==170509) {
                ++boss_battle_received_;
                push({E::BossBattle,0,0,payload.in_progress.get() ? 1 : 0});
            } else if constexpr (Id==170070) {
                // Keep unrelated casts out of
                // the ordered combat queue. Interrupted arms can have ID 0.
                const auto skill = payload.skill_sheet_id.get();
                if (skill && !combat::meter::is_encounter_skill(skill)) return;
                const auto size = payload.action_name.size();
                if (!size || size > 64 || payload.channel_object_id.get() <= 0) return;
                auto name = payload.action_name.str();
                if (!name.empty() && name.back() == '\0') name.pop_back();
                if (!skill && name != "SelfDestruct_Right_Fail" && name != "SelfDestruct_Left_Fail") return;
                if (name.empty() || name.find('\0') != std::string::npos) return;
                E::Event action{E::Action,payload.channel_object_id.get()};
                action.skill = skill;
                action.name = std::move(name);
                push(std::move(action));
            } else if constexpr (Id==170212) {
                push({E::Health,0,payload.channel_object_id.get(),health(payload.payload)});
            } else if constexpr (Id>=170213 && Id<=170217) {
                // SetHealth2..6 publish an opaque value. Carry only routing
                // metadata into the meter. A byte count is not an HP sample.
                ++health_variant_received_[Id-170213];
                E::Event update{E::Health,0,payload.channel_object_id.get(),-1};
                update.health_topic=Id;
                push(std::move(update));
            } else if constexpr (Id==20548) {
                E::Event hit{E::Hit,payload.attacker_id.get(),payload.target_id.get()};
                hit.flags=static_cast<std::uint64_t>(payload.hit_flags.get());
                hit.skill=payload.skill_id.get();
                push(std::move(hit));
            } else if constexpr (Id == 21236) {
                E::Event number{E::Number,payload.attacker_id.get(),payload.target_id.get(),
                                payload.damage.get(),payload.shield_damage.get()};
                number.flags=static_cast<std::uint64_t>(payload.hit_flags.get());
                push(std::move(number));
                ++damaged_;
                meter_.damage(scope, source.sequence.get(), source.observed_time_ns.get(),
                    payload.attacker_id.get(), payload.damage.get(), payload.shield_damage.get(),
                    !offline_ && !scope.replay, payload.target_id.get());
            } else if constexpr (Id == 20056) {
                auto name = display_text(payload.character_identity.data().name.data());
                if (name.empty()) name = display_text(payload.actor_display.data().display_name.data());
                const auto& status=payload.actor_status.data();
                if(payload.character_identity.data().character_id.get()>0 && payload.character_identity.data().realm_id.get()>0)
                    push({E::Character,payload.channel_object_id.get(),payload.character_identity.data().character_id.get(),
                        status.is_set_health_encrypted.get() || status.channel_object_id.get()!=payload.channel_object_id.get() ?
                        -1:health(status.payload),payload.character_identity.data().realm_id.get(),1,name});
                else push({E::Remove,payload.channel_object_id.get()});
                meter_.appearance(scope, source.sequence.get(), payload.channel_object_id.get(),
                    payload.character_identity.data().character_id.get(),
                    payload.character_identity.data().realm_id.get(), std::move(name));
            } else if constexpr (Id == 170091) {
                std::string name = payload.display_name.str();
                if (name.size() > 512 || std::any_of(name.begin(), name.end(),
                    [](unsigned char c) { return c < 32 || c == 127; })) {
                    name.clear();
                }
                push({E::Rename,payload.channel_object_id.get(),0,0,0,0,name});
                meter_.rename(scope, source.sequence.get(), payload.channel_object_id.get(), std::move(name));
            } else if constexpr (Id == 20284) {
                push({E::Remove,payload.channel_object_id.get()});
                meter_.removed(scope, source.sequence.get(), payload.channel_object_id.get());
            } else if constexpr (Id == 171228) {
                push({E::Summon,payload.non_stackable_id.get(),payload.channel_object_id.get(),payload.owner_id.get()});
                meter_.summoned(scope, source.sequence.get(), payload.non_stackable_id.get(),
                    payload.pet_id.get(), payload.channel_object_id.get(), payload.owner_id.get());
            } else if constexpr (Id == 171229) {
                push({E::Dismiss,payload.non_stackable_id.get()});
                meter_.dismissed(scope, source.sequence.get(), payload.non_stackable_id.get());
            } else if constexpr (Id == 170957) {
                std::string name = payload.pet_name.str();
                if (name.size() > 512 || std::any_of(name.begin(), name.end(),
                    [](unsigned char c) { return c < 32 || c == 127; })) name.clear();
                meter_.pet_name(scope, source.sequence.get(), payload.pet_id.get(), std::move(name));
            } else if constexpr (Id == 20228) {
                push({E::Clear});
                meter_.clear_objects(scope, source.sequence.get());
            }
        } catch (const std::exception&) {
            meter_.mark_incomplete();
            status_.fail();
            std::cerr << "METER_TYPED_INPUT_FAILED " << Id << std::endl;
        }
    }

    template<std::size_t Index = 0>
    vinc::Result<void> subscribe_all() {
        if constexpr (Index < ids.size()) {
            constexpr auto id = ids[Index];
            auto result = context.subscribe<typename Topic<id>::Message>(Topic<id>::topic,
                [this](std::unique_ptr<typename Topic<id>::Message> message) { receive<ids[Index]>(*message); },
                {.max_message_bytes = Topic<id>::capacity});
            if (!result) { return std::unexpected(result.error()); }
            std::get<Index>(inputs_).emplace(std::move(*result));
            return subscribe_all<Index + 1>();
        }
        return {};
    }

    void stop_window() {
        if (window_.joinable()) {
            window_.request_stop();
            window_.join();
        }
    }

    void report() {
        if(offline_)meter_.finish_batch(true);
        const auto state = meter_.snapshot();
        const auto view = meter_.display();
        std::uint64_t grouped = 0;
        for (const auto& row : view.rows) grouped += row.pet_damage;
        const auto effective=ranking(view,combat::meter::CombatView::effective);
        const auto enemy=ranking(view,combat::meter::CombatView::enemy);
        const auto boss=ranking(view,combat::meter::CombatView::boss);
        const auto observed=[](std::uint64_t count,std::uint64_t amount) {
            return count ? std::to_string(amount) : std::string("null");
        };
        const auto scope = meter_.scope();
        std::cout << std::setprecision(17) << "METER {\"total\":" << state.total
            << ",\"shield\":" << state.shield << ",\"seconds\":" << state.seconds
            << ",\"effective\":" << effective.total << ",\"enemy\":" << enemy.total
            << ",\"unassigned\":" << view.unassigned+view.missing_enemy_health
            << ",\"missing_enemy_health\":" << view.missing_enemy_health
            << ",\"boss_hits\":" << boss.boss_hits << ",\"boss_numbers\":" << boss.boss_numbers
            << ",\"boss_observed\":" << observed(boss.boss_numbers,boss.boss_observed)
            << ",\"boss_health_unknown\":" << (boss.boss_health_unknown?"true":"false")
            << ",\"health_max_received\":" << health_max_received_
            << ",\"boss_battle_received\":" << boss_battle_received_
            << ",\"boss_battle_in_progress\":" << (!boss.boss_battle_in_progress ? "null" :
                (*boss.boss_battle_in_progress ? "true" : "false"))
            << ",\"boss_battle_transitions\":" << boss.boss_battle_transitions
            << ",\"dungeon_phase\":" << static_cast<unsigned>(boss.dungeon_phase.phase)
            << ",\"phase_active\":" << (boss.dungeon_phase.active ? "true" : "false")
            << ",\"phase_target_sheet\":" << boss.dungeon_phase.target_sheet
            << ",\"phase_partial\":" << (boss.dungeon_phase.partial ? "true" : "false")
            << ",\"encounter\":" << static_cast<unsigned>(boss.dungeon_phase.encounter)
            << ",\"altar_completed\":" << static_cast<unsigned>(boss.dungeon_phase.completed)
            << ",\"altar_seen\":" << static_cast<unsigned>(boss.dungeon_phase.total)
            << ",\"room_entries\":" << static_cast<unsigned>(boss.dungeon_phase.rooms)
            << ",\"arm_cast\":" << static_cast<unsigned>(boss.dungeon_phase.arm_cast)
            << ",\"arm_sheet\":" << boss.dungeon_phase.arm_sheet
            << ",\"boss_hp_max\":" << (boss.focus_hp.maximum>0 ? std::to_string(boss.focus_hp.maximum) : "null")
            << ",\"health_variant_received\":[";
        for (std::size_t i=0; i<health_variant_received_.size(); ++i)
            std::cout << (i?",":"") << health_variant_received_[i];
        std::cout << "],\"boss_health_signals\":" << boss.boss_health_signals
            << ",\"boss_health_readable\":" << boss.boss_health_readable
            << ",\"boss_hp\":" << (boss.focus_hp.current>=0 ? std::to_string(boss.focus_hp.current) : "null")
            << ",\"boss_focus_sheet\":" << (boss.focus_hp.present ? std::to_string(boss.focus_hp.sheet) : "null")
            << ",\"boss_focus_updates\":" << boss.focus_hp.updates
            << ",\"boss_verified_loss\":" << observed(boss.focus_hp.credited_hits,boss.focus_hp.credited_loss)
            << ",\"boss_all_verified_loss\":" << observed(boss.boss_credited_hits,boss.boss_credited_loss)
            << ",\"boss_gap\":" << (boss.incomplete?"true":"false")
            << ",\"boss_rows\":[";
        bool comma=false;
        for(const auto& r:boss.rows) {
            if(comma)std::cout << ',';
            std::cout << "[" << r.hits << "," << r.pet_hits << "," << r.numbers << ","
                      << observed(r.numbers,r.damage) << "," << r.pet_numbers << ","
                      << observed(r.pet_numbers,r.pet_damage) << "]";
            comma=true;
        }
        std::cout << "],\"effective_rows\":[";
        comma=false;
        for(auto& r:effective.rows) {
            if(comma)std::cout << ',';
            std::cout << "[" << r.damage << "," << r.pet_damage << "," << r.hits << "]";
            comma=true;
        }
        std::cout << "]" << ",\"display_rows\":" << view.rows.size() << ",\"included_pet_damage\":" << grouped
            << ",\"last_gap_topic\":" << state.last_gap_topic
            << ",\"label_capacity\":" << (state.label_capacity ? "true" : "false")
            << ",\"gaps\":" << state.gaps << ",\"excluded\":" << state.excluded
            << ",\"received\":" << received_ << ",\"damage_received\":" << damaged_
            << ",\"timed\":" << (state.timed ? "true" : "false")
            << ",\"incomplete\":" << (state.incomplete ? "true" : "false")
            << ",\"offline_execution\":" << (offline_ ? "true" : "false")
            << ",\"raw_publisher\":" << scope.raw_publisher << ",\"session\":" << scope.session
            << ",\"connection\":" << scope.connection << ",\"segment\":" << state.segment
            << ",\"rows\":[";
        bool separator = false;
        for (const auto& row : state.rows) {
            if (separator) {
                std::cout << ',';
            }
            separator = true;
            // No names in machine reports: only bounded auxiliary scalars.
            std::cout << "{\"actor\":" << row.actor << ",\"damage\":" << row.damage
                << ",\"shield\":" << row.shield << ",\"hits\":" << row.hits
                << ",\"dps\":" << row.dps << ",\"share\":" << row.share
                << ",\"named\":" << (!row.name.empty() ? "true" : "false") << '}';
        }
        std::cout << "]}" << std::endl;
    }

public:
    CombatMeter() : BaseModule("meter") {}
    ~CombatMeter() override { stop_window(); }

    vinc::Result<void> on_start(const std::vector<std::string>& args) override {
        bool demo = false;
        bool headless = false;
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "--offline") {
                offline_ = true;
            } else if (args[i] == "--demo") {
                demo = true;
            } else if (args[i] == "--headless") {
                headless = true;
            } else {
                return std::unexpected(vinc::Error{vinc::module_system::ErrorCode::InvalidArgument,
                    vinc::module_system::ErrorOperation::StartHook});
            }
        }
        std::vector<combat::commands::Entry> commands{
            {"observes", "【查詢】檢查戰鬥統計是否使用指定訊息，使用時回傳 0，否則回傳 1。", {
                vinc::CommandObject{{"name", "messageId"}, {"type", "string"}, {"required", true},
                    {"description", "十進位訊息 ID 字串，不加前導零或正負號。"}},
            }},
            {"result", "【查詢】失敗回傳 1，視窗正常關閉為 0。等待關閉或使用無視窗模式時回傳 10。"},
            {"summary", "【查詢】取得主題數、接收筆數、來源缺口與離線模式狀態。"},
            {"healthy", "【查詢】戰鬥統計未失敗時回傳 0，缺口另見 summary。"},
            {"damage-seen", "【查詢】已觀測到傷害或目前有有效傷害資料時回傳 0。"},
            {"count", "【查詢】取得實例累計接收的事件筆數，重設畫面後仍保留。"},
            {"reset", "【操作】重設戰鬥統計畫面與缺口提示。"},
            {"report", "【診斷】將目前的戰鬥統計報告寫至標準輸出。"},
        };
        if (!offline_) {
            commands.insert(commands.end(), {
                {"source-on", "【操作】將即時戰鬥統計標為已開始監聽。"},
                {"source-gap", "【操作】標記擷取中斷。"},
                {"appearance-rejected", "【操作】將角色外觀資料遭拒標為缺口，保留目前的擷取連線。"},
            });
        }
        if (auto catalog = combat::commands::describe(context.commands, std::move(commands)); !catalog)
            return catalog;
        auto subscriptions = subscribe_all();
        if (!subscriptions) { return std::unexpected(subscriptions.error()); }
        if (!headless) {
            std::promise<bool> ready;
            auto future = ready.get_future();
            window_ = std::jthread([this, demo, ready = std::move(ready)](std::stop_token stop) mutable {
                combat::meter::run_window(stop,
                    [this] {
                        std::lock_guard lock(mutex_);
                        auto snapshot = meter_.display();
                        snapshot.replay |= offline_;
                        snapshot.listening = listening_;
                        snapshot.incomplete |= source_gap_;
                        snapshot.capture_gap = source_gap_;
                        return snapshot;
                    },
                    [this] { std::lock_guard lock(mutex_); reset_view(); },
                    demo, std::move(ready), [this] {
                        std::lock_guard lock(mutex_);
                        status_.closed();
                    });
            });
            if (future.wait_for(std::chrono::seconds(5)) != std::future_status::ready || !future.get()) {
                stop_window();
                return std::unexpected(vinc::Error{vinc::module_system::ErrorCode::HookFailed,
                    vinc::module_system::ErrorOperation::StartHook});
            }
            std::cout << "METER_WINDOW_READY" << std::endl;
        }
        module_health_.set(context.health, Health::Waiting);
        std::cout << "METER_READY 20261217 effective_health damage21236 summoned_pets "
            << (offline_ ? "offline_execution" : "observed_subscription") << std::endl;
        return {};
    }

    vinc::Result<void> main() override {
        unsigned burst = 0;
        while (context.living()) {
            const auto before = meter_.discontinuities();
            auto batch = context.pumpOnce();
            if (!batch) {
                std::lock_guard lock(mutex_);
                status_.fail();
                module_health_.set(context.health, Health::Failed);
                meter_.mark_incomplete();
                return std::unexpected(batch.error());
            }
            if (batch->stopped) { break; }
            const auto oversized = std::apply([](const auto&... input) {
                return (input->stats().oversized_messages + ...);
            }, inputs_);
            if (batch->lost_messages || oversized > oversized_) {
                std::lock_guard lock(mutex_);
                delivery_gap();
                // accept() already handled sequence loss before the callbacks
                // after the gap. Do not erase fresh names in the same batch.
                if (oversized > oversized_ || before == meter_.discontinuities()) meter_.mark_incomplete(true);
            }
            oversized_ = oversized;
            {
                std::lock_guard lock(mutex_);
                meter_.finish_batch();
                module_health_.set(context.health,
                    status_.failed() ? Health::Failed :
                    source_gap_ || delivery_gap_ ? Health::Gap :
                    received_since_reset_ ? Health::Receiving : Health::Waiting);
            }
            // A live frame can fill multiple 32-slot topics at once. Drain
            // a bounded burst before sleeping. Keep the idle/replay cadence.
            if (!offline_ && batch->callbacks >= 8 && burst < 3) {
                ++burst;
                std::this_thread::yield();
            } else {
                burst = 0;
                std::this_thread::sleep_for(std::chrono::milliseconds(offline_ ? 10 : 2));
            }
        }
        return {};
    }

    vinc::Result<vinc::CommandReply> module_interface(std::vector<std::string> args) override {
        if (args.size() == 3 && args[1] == "observes") {
            for (const auto id : ids) {
                if (args[2] == std::to_string(id)) {
                    return 0;
                }
            }
            return 1;
        }
        if (args.size() != 2) { return 2; }
        if (args[1] == "result") { return status_.result(); }
        std::lock_guard lock(mutex_);
        if (args[1] == "summary") {
            return vinc::CommandReply::success({{"topics",ids.size()}, {"received",received_},
                {"source_gap",source_gap_ || delivery_gap_}, {"offline",offline_}});
        }
        if (args[1] == "healthy") { return status_.failed() ? 1 : 0; }
        if (!offline_ && args[1] == "source-on") { listening_ = true; return 0; }
        if (!offline_ && (args[1] == "source-gap" || args[1] == "appearance-rejected")) {
            source_gap_ = true;
            module_health_.set(context.health,Health::Gap);
            if (args[1] == "source-gap") meter_.capture_interrupted();
            return 0;
        }
        if (args[1] == "damage-seen") { return damaged_ || !meter_.snapshot().effective.empty() ? 0 : 1; }
        if (args[1] == "count") { return static_cast<std::int32_t>(std::min<std::uint64_t>(received_, INT32_MAX)); }
        if (args[1] == "reset") { reset_view(); return 0; }
        if (args[1] == "report") { report(); return 0; }
        return 2;
    }

    vinc::Result<void> on_stop() override {
        stop_window();
        std::lock_guard lock(mutex_);
        std::cout << "METER_STOPPED" << std::endl;
        return {};
    }
};
} // namespace
REGISTER_MODULE(CombatMeter, "CombatMeter")
