// 自己一個檔：Apple 的標頭跟 JUCE 有同名的東西，不能放在一起
#include "FindFile.h"

#include <CoreServices/CoreServices.h>

namespace nong
{
std::vector<std::string> findByName (const std::string& name)
{
    std::vector<std::string> out;
    std::string q = "kMDItemFSName == \"";
    for (char c : name) { if (c == '"' || c == '\\' || c == '*') q += '\\'; q += c; }
    q += "\"";
    CFStringRef text = CFStringCreateWithBytes (nullptr, (const UInt8*) q.data(), (CFIndex) q.size(), kCFStringEncodingUTF8, false);
    if (text == nullptr) return out;
    MDQueryRef query = MDQueryCreate (nullptr, text, nullptr, nullptr);
    CFRelease (text);
    if (query == nullptr) return out;
    MDQuerySetMaxCount (query, 100);
    if (MDQueryExecute (query, kMDQuerySynchronous))
        for (CFIndex i = 0; i < MDQueryGetResultCount (query); ++i)
        {
            auto item = (MDItemRef) const_cast<void*> (MDQueryGetResultAtIndex (query, i));
            if (item == nullptr) continue;
            if (auto path = (CFStringRef) MDItemCopyAttribute (item, kMDItemPath))
            {
                std::string s ((size_t) CFStringGetMaximumSizeForEncoding (CFStringGetLength (path), kCFStringEncodingUTF8) + 1, '\0');
                if (CFStringGetCString (path, s.data(), (CFIndex) s.size(), kCFStringEncodingUTF8)) { s.resize (std::char_traits<char>::length (s.c_str())); out.push_back (s); }
                CFRelease (path);
            }
        }
    CFRelease (query);
    return out;
}
}
