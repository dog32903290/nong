#pragma once
#include <string>
#include <vector>

namespace nong
{
// 用 Spotlight 照檔名（完全一樣）找檔案，回傳路徑。會等它找完，不要在音訊或介面執行緒叫。外接碟沒有索引的找不到
std::vector<std::string> findByName (const std::string& name);
}
