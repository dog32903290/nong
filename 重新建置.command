#!/bin/zsh
# 雙擊這個檔：重新編譯「弄」和「Nong Send」，裝到 Live 找得到的地方，並把獨立版放到這個資料夾。
# 改過 nong/source 裡的程式之後才需要跑。
#
# Live 開著也可以跑：安裝是把舊的整包移走、新的整包放進來，不會去改寫 Live 正在用的檔。
# 但 Live 要重開才會載入新版。
set -e
cd "$(dirname "$0")/nong"
B=~/Library/Caches/nong-build
A="$B/Nong_artefacts/Release"
T="$B/NongSend_artefacts/Release"
export PATH="/opt/homebrew/bin:$PATH"

# Xcode 更新後還沒同意授權條款時，系統的編譯器會被擋住：改用 Command Line Tools
/usr/bin/c++ --version >/dev/null 2>&1 || export DEVELOPER_DIR=/Library/Developer/CommandLineTools
cmake -G Ninja -S . -B "$B" -DCMAKE_BUILD_TYPE=Release -DNONG_INSTALL=OFF
cmake --build "$B" --target Nong_Standalone Nong_VST3 Nong_AU NongSend_VST3 NongSend_AU

# 整包換掉：先在暫存區放好新的並簽好，再把舊的移走、新的就位
swap() {   # $1 = 編好的那包　$2 = 要放的位置
    local src="$1" dst="$2" stage="$(mktemp -d)"
    local new="$stage/$(basename "$2")"
    mkdir -p "$(dirname "$dst")"
    cp -R "$src" "$new"
    codesign --force --deep -s - "$new" 2>/dev/null
    if [ -e "$dst" ]; then mv "$dst" "$stage/old"; fi
    mv "$new" "$dst"
    rm -rf "$stage"
}
swap "$A/VST3/Nong.vst3"       ~/Library/Audio/Plug-Ins/VST3/Nong.vst3
swap "$A/AU/Nong.component"    ~/Library/Audio/Plug-Ins/Components/Nong.component
swap "$T/VST3/Nong Send.vst3"       ~/Library/Audio/Plug-Ins/VST3/"Nong Send.vst3"
swap "$T/AU/Nong Send.component"    ~/Library/Audio/Plug-Ins/Components/"Nong Send.component"
swap "$A/Standalone/Nong.app"  "$(cd .. && pwd)/Nong.app"
killall -9 AudioComponentRegistrar 2>/dev/null || true   # 讓系統重新認 AU

echo
echo "完成。獨立版：_插件/Nong.app　VST3／AU（Nong、Nong Send）：~/Library/Audio/Plug-Ins/"
if pgrep -x Live > /dev/null; then echo "Live 正開著：存檔、重開 Live 才會是新版。"; fi
if pgrep -x Nong > /dev/null; then echo "獨立版正開著：關掉再開才會是新版。"; fi
