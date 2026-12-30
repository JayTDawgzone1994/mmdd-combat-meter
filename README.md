# MMDD 戰鬥統計

這個 C++ 模組訂閱 MMDD 的 22 個遊戲事件，整理每次命中、實際扣血及寵物歸屬，並在 Windows 獨立視窗呈現排行和個人分析。想知道多人同時命中時怎麼分配傷害，可以先看[隊友傷害計算範例](WALKTHROUGH.md)。

- **只研究算法**可以直接編譯核心和合成測試，無須遊戲、帳號或 SDK。
- **開發訂閱模組**可以另建 Open-VINC 主程式與戰鬥視窗。你需要提供相同版本的事件發布端，才會出現戰鬥數據。此處不含遊戲封包擷取、協定解析、舊版錄製轉換或 MMDD 啟動器。獨立主程式不會自動連到已安裝的 MMDD。

## 在本機驗證統計

需要 CMake 3.24 以上、Ninja 與支援 C++23 的編譯器。在專案根目錄執行下列命令。若使用 MSVC，請先開啟 Visual Studio x64 Native Tools 命令提示字元。

```sh
cmake -S . -B build/core -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/core --parallel 2
ctest --test-dir build/core --output-on-failure
```

兩個測試都使用程式內建立的事件。可直接修改測試數值重跑，觀察不同判斷的結果。

| 測試 | 驗證內容 |
| --- | --- |
| [typed_meter_test](tests/typed_meter_test.cpp) | 名稱晚到、物件編號重用、切換連線、寵物歸屬、事件缺漏和視窗重設 |
| [effective_meter_test](tests/effective_meter_test.cpp) | 多人命中、護盾、無法歸屬的扣血、缺少血量、個人技能與特性、首領機制 |

## 建置 Windows 訂閱模組

使用 Windows x64、MSVC、CMake、Ninja、Python 3.11 以上、[MMDD SDK](https://github.com/JayTDawgzone1994/mmdd-sdk/tree/6cb3bab1ac970cf60c911a9a462b7c6377b92c35) 與該 SDK [鎖定的 Open-VINC 0.3.2](https://github.com/JayTDawgzone1994/mmdd-sdk/blob/6cb3bab1ac970cf60c911a9a462b7c6377b92c35/sdk/tools/sdk.lock.json)。協定版本為 `20261217`。

在 Visual Studio x64 Native Tools 命令提示字元開啟 PowerShell，依手上的 SDK 路徑調整前兩行。`MMDD_SDK` 指向包含 `sdk/` 的倉庫根目錄。`OPEN_VINC_SDK` 指向包含 `lib/cmake/vinc/` 的獨立 SDK 目錄。

```powershell
$Mmdd = (Resolve-Path '../mmdd-sdk').Path
$Vinc = (Resolve-Path 'C:/SDK/Open-VINC/sdkp').Path
$Python = (Get-Command python.exe -CommandType Application | Select-Object -First 1).Source
cmake -S . -B build/module -G Ninja -DCMAKE_BUILD_TYPE=Release -DMMDD_BUILD_MODULE=ON "-DMMDD_SDK=$Mmdd" "-DOPEN_VINC_SDK=$Vinc" "-DPython3_EXECUTABLE=$Python"
cmake --build build/module --parallel 2
ctest --test-dir build/module --output-on-failure
```

產物在 `build/module/output/CombatMeterHost/Release/`。主程式 `CombatMeterHost.exe` 與 `runtime/` 需保留在同一目錄。此建置供模組開發使用，請勿將 DLL 直接覆蓋到玩家版安裝目錄。執行前請查看 [SDK 範例的本機通訊埠說明](https://github.com/JayTDawgzone1994/mmdd-sdk#執行第一個模組)，避免和其他範例同時占用。

在 Open-VINC Shell 輸入 `CombatMeter` 啟動視窗，或用 `CombatMeter --headless` 啟動無視窗模式。兩者擇一。可用 `meter summary` 檢查接收筆數、`meter reset` 重設統計。用 `--offline` 標示外部重播來源，用 `--demo` 切換合成資料視圖，這兩個選項都不會自行產生或讀取資料。視窗位置及釘選偏好保存在 `%LOCALAPPDATA%/MMDD-Combat-Meter/WindowPositions/`。

### SDK 相容性

本專案使用公開的 `mmdd-sdk` 提交 `6cb3bab` 與 MMDD v0.3.1 隨附的開發套件分別驗證過建置。兩套 SDK 的訊息定義相同，但有 8 個 topic 的緩衝容量不同。整合時請讓發布端與訂閱端使用同一份 SDK，在同一個相容的 Open-VINC 應用程式內測試。

## 從事件到排行

1. [CMakeLists.txt](CMakeLists.txt) 的 `meter_ids` 選出 22 個 GC topic。SDK 依相依關係生成型別。[訂閱端](src/modules/meter/combat_meter_module.cpp)逐筆使用 `Topic::matches` 核對版本與欄位，再取出事件。合成發布端可參考 [SDK 的 Lazy Publisher 範例](https://github.com/JayTDawgzone1994/mmdd-sdk/blob/6cb3bab1ac970cf60c911a9a462b7c6377b92c35/example/fixture.cpp)，改成清單內的 topic，並提供有效的來源、序號和時間。範例本身的待機事件不在此清單內。
2. [TypedMeter](src/modules/meter/typed_meter.hpp)按發布來源、連線和工作階段隔離資料。中途訂閱不補發歷史，缺少身分或血量基準時要等下一筆可用事件。換線後會重新確認身分。
3. [有效傷害](src/modules/meter/effective_meter.hpp)在同一幀、同一目標上配對命中和扣血。明確扣血才列入排行，無法唯一分配時跳過。已確認的寵物歸入主人。首領頁可單獨統計命中，缺少傷害數值時顯示「—」。多人副本可能低估隊友輸出。
4. [個人分析](src/modules/meter/personal_damage.hpp)計算對已辨識怪物的正傷害飄字，含護盾吸收量，寵物另列。暴擊與連擊可同時發生。不同分頁可能包含同一擊，請勿相加。

## 參與開發

請參閱[貢獻指引](CONTRIBUTING.md)。本倉庫的程式碼採用 [MIT 授權](LICENSE)，外部 SDK 及其相依套件各自遵循原授權。
