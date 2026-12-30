# 參與開發

## 回報問題

遇到某次扣血算到錯的角色、寵物未併入主人，或統計頁的數字不好理解，可以到 [Issues](https://github.com/JayTDawgzone1994/mmdd-combat-meter/issues) 留言。

- 提供模組提交版本、作業系統、重現步驟、預期與實際結果。若有使用 SDK，請附 MMDD SDK 和 Open-VINC 版本。
- 使用簡短的合成事件重現。請勿上傳實際封包、錄製、玩家資料、登入資訊、本機設定、完整日誌或執行檔。
- 修正歸屬時，請同時測試能判定和不能判定的情形。例如兩位角色同時命中，只有其中一人有可核對的傷害數字，再移除那筆數字。兩次的預期歸屬應分開說明。

## 提交修改

1. 依 [README](README.md) 的步驟建置並執行離線測試。針對問題補一個最小測試，再驗證修正。
2. 涉及訂閱的改動請另外建置模組，說明所需的 topic，以及切換連線、收到不完整資料或停止訂閱時的行為。
3. Pull request 附上測試命令、結果和相容性影響。僅提交自己有權以 [MIT](LICENSE) 授權的程式與文件。請勿把 SDK、遊戲檔案或建置產物放進倉庫。

## 相關專案

- [MMDD SDK](https://github.com/JayTDawgzone1994/mmdd-sdk) 提供訊息型別及訂閱範例。
- [副本領航員](https://github.com/JayTDawgzone1994/mmdd-raid-navigator) 是另一個官方 C++ 模組。
- [副本領航員社群資源](https://github.com/JayTDawgzone1994/mmdd-community) 接受提醒清單的內容回報。

本倉庫的 MIT 授權涵蓋這裡提供的原始碼及文件。外部相依套件沿用各自的授權條件。
