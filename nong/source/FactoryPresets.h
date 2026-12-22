// 弄 — 內建 preset（只有資料，不依賴 JUCE）
//
// text：用空白分開的 key=value。key 是參數 id，value 是真實單位（選單、整數寫編號，開關寫 0/1）。
//       沒寫到的參數 = 預設值。
// 指派：m<來源>.<格>=<去處>[@軌道]。來源 0–3 = LFO 1–4，4–7 = Macro 1–4，8 = 音量跟隨；格從 0 起算。
//       推多少寫在對應的 amt（從 1 起算）：m0.0 對 lfo1_amt1，m4.1 對 mac1_amt2，m8.0 對 env_amt1。
// 不碰：窗的位置和長度、IN、Mute、Master、播放、Freeze、錄音帶、場景。所以換 preset 不會動到已經選好的聲音。
#pragma once

namespace nong
{
struct FactoryPreset { const char* category; const char* name; const char* text; };

inline constexpr FactoryPreset kFactoryPresets[] = {

    // ==================== Init ====================
    // 全部回到預設：四條軌道四小節換一圈，沒有粒子、沒有序列。從零開始時用。
    { "Init", "Init", "" },

    // ==================== Handoff ====================
    // 八小節一圈的慢溶接，低頻先換、高頻後換。先用這個聽四個素材合不合；想更黏就加 Band Spread。
    { "Handoff", "Slow Weave", "dealRate=8 spread=0.5" },
    // Listen 主角：每個頻段給當下最大聲的軌道，鳥一叫高頻就歸鳥。放動態大的錄音；Listen 轉小 = 輪子管比較多。
    { "Handoff", "Loudest Wins", "dealListen=0.8 dealRate=8 spread=0.25 t1_gain=-4 t2_gain=-4 t3_gain=-4 t4_gain=-4" },
    // Listen 反過來：頻段讓給比較安靜的軌道，平常被蓋住的底噪和遠處浮上來。適合一條很滿、三條很空。
    { "Handoff", "Fill the Gaps", "dealListen=-0.75 dealRate=9 spread=0.3" },
    // Cross 主角：每條軌道留自己的細節，套上別條的頻譜形狀。口風琴配城市最明顯；太糊就把 Cross 再轉小一點。
    { "Handoff", "Borrowed Body", "dealCross=0.6 dealRate=7 spread=0.4 t1_gain=-5 t2_gain=-5 t3_gain=-5 t4_gain=-5" },
    // Drift 主角：每個頻段的輪子轉得不一樣快，圖案很久才會重複。放著讓它自己長；Handoff Bars 轉快更看得出來。
    { "Handoff", "Never Twice", "dealDrift=1 dealRate=6 spread=0.35 spreadMode=1 hardness=0.2" },
    // Smear 主角：交出去的頻段凍住、糊開，拖一條尾巴進下一條軌道。素材有短促的聲音（鳥、敲擊）時尾巴最清楚。
    { "Handoff", "Frozen Wake", "dealSmear=0.7 dealRate=7 spread=0.45 hardness=0.15 t1_gain=-2 t2_gain=-2 t3_gain=-2 t4_gain=-2" },
    // Space 主角：每個頻段換手時從左邊進來、右邊出去，像有東西一直經過。用耳機聽；Pan 先留在中間。
    { "Handoff", "Passing By", "dealSpace=0.9 dealRate=7 spread=0.6 t1_gain=-2 t2_gain=-2 t3_gain=-2 t4_gain=-2" },
    // 五種融合各開一點，沒有一種特別突出，目標是四條聽起來像同一個聲音。拿來當起點，再把其中一種往上推。
    { "Handoff", "One Voice", "dealListen=0.3 dealCross=0.35 dealDrift=0.4 dealSmear=0.25 dealSpace=0.35 dealRate=8 spread=0.4 t1_gain=-2 t2_gain=-2 t3_gain=-2 t4_gain=-2" },
    // 先用每軌效果器把來源的頻率撐寬再混：1 軌往下加 Sub、2 軌往上加 Octave、3 軌 Fold 加泛音、4 軌 Shift 錯開。　素材頻段太擠、換手聽不出差別時用；哪條太多就轉那條的 Mix。
    { "Handoff", "Wider Sources", "t1_fxType=4 t1_fxMix=0.4 t2_fxType=3 t2_fxMix=0.4 t3_fxType=2 t3_fxAmt=0.35 t3_fxMix=0.35 t4_fxType=5 t4_fxAmt=0.4 t4_fxMix=0.35 dealRate=8 spread=0.6 dealListen=0.3 t1_gain=-4 t2_gain=-4 t3_gain=-5 t4_gain=-4" },

    // ==================== Grain ====================
    // 雨：短粒子不照格線、大小聲不一、散在左右。Density 是雨量，Size 是雨滴大小；窗放在有細節的地方。
    { "Grain", "Rain", "grainOn=1 grainRate=9 grainSize=70 grainJitter=1 grainDens=0.85 grainAtk=0.05 grainRel=0.8 grainSizeRnd=0.5 grainLevelRnd=0.45 grainPitchRnd=3 spray=400 scatter=0.9 chaos=0.8" },
    // 幾乎凍在一點：讀的位置只剩 2 %，長粒子疊成一片。點波形選要凍哪裡；Scan 轉到 0 就完全停住。
    { "Grain", "Frozen Point", "grainOn=1 grainRate=8 grainSize=450 grainJitter=0.5 spray=70 scatter=0.5 dealRate=8 spread=0.5 t1_speed=0.02 t2_speed=0.02 t3_speed=0.02 t4_speed=0.02" },
    // 玻璃雲：高八度和五度的粒子，每顆在不同頻率發亮。Filt Rnd 是閃的範圍，Q 越高越像玻璃。
    { "Grain", "Glass Cloud", "grainOn=1 grainRate=9 grainSize=180 grainJitter=0.8 grainAtk=0.15 grainRel=0.85 grainPitchRnd=12 grainScale=5 grainFiltType=2 grainFiltHz=3500 grainFiltQ=4 grainFiltRnd=1.8 spray=250 scatter=1 t1_pitch=12 t2_pitch=12 t3_pitch=12 t4_pitch=12 t1_speed=0.3 t2_speed=0.3 t3_speed=0.3 t4_speed=0.3 dealSpace=0.4" },
    // 和弦：粒子的音高落在五聲音階上，單音素材會變成一團和弦。口風琴最好用；想換和弦就換 Scale 或 Seed。
    { "Grain", "Chord Choir", "grainOn=1 grainRate=8 grainSize=500 grainJitter=0.6 grainAtk=0.4 grainRel=0.5 grainPitchRnd=12 grainScale=4 spray=120 scatter=0.7 t1_speed=0.15 t2_speed=0.15 t3_speed=0.15 t4_speed=0.15 dealRate=8 spread=0.4 dealSmear=0.3 t1_gain=-2 t2_gain=-2 t3_gain=-2 t4_gain=-2" },
    // 咔噠：很短、起頭硬切的粒子排在格線上，素材變成一排敲擊。Size 決定是點還是塊，Note 決定多密。
    { "Grain", "Click Loom", "grainOn=1 grainRate=7 grainSize=32 grainAtk=0 grainRel=0.1 grainLevelRnd=0.3 grainSizeRnd=0.3 spray=60 scatter=0.6 chaos=0.25 dealDepth=0.5 dealRate=6" },
    // 哇：每顆粒子自己打開再關上。Filt Env 是開多大，轉成負的就變成往裡縮；Note 放慢可以一顆一顆聽。
    { "Grain", "Wah Drops", "grainOn=1 grainRate=5 grainSize=420 grainAtk=0.35 grainRel=0.6 grainFiltType=1 grainFiltHz=350 grainFiltQ=3.5 grainFiltEnv=3.5 grainFiltRnd=0.7 spray=80 scatter=0.4 dealDepth=0.6" },
    // 倒帶：全部倒著播、慢慢長大再突然斷，讀的位置也往回走。適合放在段落要收的地方；Reverse 轉到一半會正反混著。
    { "Grain", "Rewind", "grainOn=1 grainRate=5 grainSize=380 grainRev=1 grainAtk=0.9 grainRel=0.05 spray=40 scatter=0.35 dealDepth=0.7 t1_speed=-1 t2_speed=-1 t3_speed=-1 t4_speed=-1" },
    // 1 軌照常連續播當底，另外三軌切成碎粒子撒在上面。把最完整的錄音放 1 軌；碎的太吵就轉 Density。
    { "Grain", "Dust on Floor", "grainOn=1 grainRate=9 grainSize=70 grainJitter=0.9 grainDens=0.7 grainAtk=0.1 grainRel=0.7 grainLevelRnd=0.5 grainPitchRnd=7 grainScale=5 spray=500 scatter=0.9 t1_count=0 dealDepth=0.6 dealRate=8 spread=0.4 t1_gain=-2" },

    // ==================== Motion ====================
    // LFO 1 慢慢推四條軌道的窗、LFO 2 推讀的速度，一直在錄音裡找地方。窗先拉到檔案中間，往兩邊才都有得走。
    { "Motion", "Wandering Window", "lfo1_rate=9 lfo1_wave=4 lfo1_spread=1 lfo1_smooth=200 m0.0=start lfo1_amt1=0.2 lfo2_rate=8 lfo2_spread=1 m1.0=speed lfo2_amt1=0.06 dealRate=8 spread=0.4" },
    // LFO 1 讓四條軌道輪流左右擺，LFO 2 讓音量跟著輕輕起伏。人聲、鳥放進去會像在房間裡繞。
    { "Motion", "Pan Carousel", "lfo1_rate=6 lfo1_spread=1 m0.0=pan lfo1_amt1=0.8 lfo2_rate=6 lfo2_phase=0.25 lfo2_spread=1 m1.0=gain lfo2_amt1=0.08 dealRate=7 spread=0.3 t1_gain=-3 t2_gain=-3 t3_gain=-3 t4_gain=-3" },
    // 四條軌道各有一個高切，由 LFO 1 輪流打開關上，像潮水。LFO 1 的 Amount 是潮差，Jitter 讓它不那麼規矩。
    { "Motion", "Filter Tide", "t1_filtType=8 t2_filtType=8 t3_filtType=8 t4_filtType=8 t1_filtFreq=1800 t2_filtFreq=1800 t3_filtFreq=1800 t4_filtFreq=1800 t1_filtQ=1.4 t2_filtQ=1.4 t3_filtQ=1.4 t4_filtQ=1.4 lfo1_rate=7 lfo1_spread=1 lfo1_jitter=0.15 m0.0=filtFreq lfo1_amt1=0.5 dealRate=8 spread=0.35" },
    // LFO 推的是換手本身：四條的相位被亂推，Band Spread 一直開合，所以誰先誰後每圈不同。看著相位環聽最清楚。
    { "Motion", "Leaning Wheel", "lfo1_rate=7 lfo1_wave=4 lfo1_spread=1 m0.0=phase lfo1_amt1=0.4 lfo2_rate=9 m1.0=spread lfo2_amt1=0.7 m1.1=hardness lfo2_amt2=0.4 dealRate=7 spread=0.45 hardness=0.25" },
    // 送聲音進 Audio In 就會動：外面越大聲，2–4 軌越往後退、換手的尾巴越長。1 軌不退。沒有送聲音時就是一般的慢換手。
    { "Motion", "Give Way", "envGain=18 envAtk=15 envRel=450 m8.0=gain@2 env_amt1=-0.4 m8.1=gain@3 env_amt2=-0.4 m8.2=gain@4 env_amt3=-0.4 m8.3=dealSmear env_amt4=0.8 dealRate=8 spread=0.4" },

    // ==================== Rhythm ====================
    // Tresillo 切在慢換手上，加一點 Swing。每一下切到的是不同軌道的不同頻段；Seq Depth 轉小會露出底下的聲音。
    { "Rhythm", "Tresillo Weave", "seqOn=1 seqPat=10 seqSwing=0.25 seqDepth=0.85 dealRate=6 spread=0.6 hardness=0.3" },
    // 方波閘門配快換手，連續的錄音變成一直往前推的節奏，左右有頻段在跑。素材越滿越有力。
    { "Rhythm", "Trance Relay", "seqOn=1 seqPat=7 seqDepth=0.9 dealRate=5 hardness=0.25 spread=0.5 dealSpace=0.5" },
    // 收音機轉台：聲音一直在，重複、低通、降位元輪流切進來。RP 排 5 格、BT 排 7 格，落點每圈不同。
    { "Rhythm", "Lost Station", "seqOn=1 seqPat=46 seqLenRP=5 seqLenBT=7 seqLP=1100 seqHP=1800 seqBits=8 seqSR=6000 dealRate=6 spread=0.5 spreadMode=1 hardness=0.3" },
    // 壞掉的帶子：重複、悶掉、取樣率掉下來，底下的換手還拖著尾巴。SR 轉低更爛；RP 排 11 格所以卡的地方會走位。
    { "Rhythm", "Broken Reel", "seqOn=1 seqPat=47 seqLenRP=11 seqLP=900 seqSR=5000 seqSwing=0.15 dealRate=7 spread=0.4 dealSmear=0.35 t1_gain=-2 t2_gain=-2 t3_gain=-2 t4_gain=-2" },
    // 碎拍切在粒子上：粒子照 1/32 排，序列再挖出 Breakbeat，中間夾重複和濾波。Swing 可以再加；Chaos 是誰被切到。
    { "Rhythm", "Chopped Seeds", "seqOn=1 seqPat=50 seqSwing=0.3 seqDepth=0.75 seqLP=1400 seqHP=900 seqBits=8 seqSR=7000 grainOn=1 grainRate=7 grainSize=220 grainAtk=0.03 grainRel=0.3 chaos=0.4 spray=90 scatter=0.5 dealDepth=0.5 dealRate=6" },

    // ==================== Perform ====================
    // 用手玩換手。四顆都在 0 時是很普通的慢溶接。　M1 = 散開（Band Spread＋Drift）　M2 = 聽聲音（Listen）　M3 = 拖尾巴、跑左右（Smear＋Space）　M4 = 變硬（Hardness）
    { "Perform", "Weave Hands", "dealRate=7 spread=0.25 t1_gain=-3 t2_gain=-3 t3_gain=-3 t4_gain=-3 m4.0=spread mac1_amt1=1 m4.1=dealDrift mac1_amt2=1 m5.0=dealListen mac2_amt1=0.9 m6.0=dealSmear mac3_amt1=1 m6.1=dealSpace mac3_amt2=1 m7.0=hardness mac4_amt1=0.8" },
    // 用手玩粒子。四顆都在 0 時是一片乾淨的慢粒子。　M1 = 打碎（Size 變短＋Jitter＋Level Rnd）　M2 = 散開（Spray＋Scatter＋Chaos）　M3 = 和弦（Pitch Rnd，落在五聲音階）　M4 = 打開（Grain Filter 往上）
    { "Perform", "Grain Hands", "grainOn=1 grainRate=8 grainSize=320 grainAtk=0.3 grainRel=0.6 grainJitter=0.2 grainScale=4 grainFiltType=1 grainFiltHz=1500 grainFiltQ=1.2 spray=30 scatter=0.2 dealRate=8 spread=0.4 t1_speed=0.4 t2_speed=0.4 t3_speed=0.4 t4_speed=0.4 m4.0=grainSize mac1_amt1=-0.75 m4.1=grainJitter mac1_amt2=1 m4.2=grainLevelRnd mac1_amt3=1 m5.0=spray mac2_amt1=0.6 m5.1=scatter mac2_amt2=1 m5.2=chaos mac2_amt3=1 m6.0=grainPitchRnd mac3_amt1=1 m7.0=grainFiltHz mac4_amt1=0.85" },
    // 用手玩節奏。M1 在 0 時聽不到閘門，只有 glitch 在動；推上去才切開。　M1 = 切開（Seq Depth 0→90 %）　M2 = 變悶（LP 往下）　M3 = 弄壞（Bits＋SR 往下）　M4 = 收短（Gate＋Release，要先推 M1 才聽得到）
    { "Perform", "Break Hands", "seqOn=1 seqPat=52 seqDepth=0 seqLP=4000 seqHP=600 seqBits=10 seqSR=12000 seqLenRP=7 dealRate=6 spread=0.5 hardness=0.3 m4.0=seqDepth mac1_amt1=0.9 m4.1=seqDepth mac1_amt2=0.9 m5.0=seqLP mac2_amt1=-0.9 m6.0=seqBits mac3_amt1=-0.5 m6.1=seqSR mac3_amt2=-0.75 m7.0=seqGate mac4_amt1=-0.35 m7.1=seqR mac4_amt2=-0.3" },
    // 用手帶一整段的起伏。四條軌道都在，慢慢推就是一條曲線。　M1 = 往後走（四個窗一起往檔案後面推）　M2 = 關燈（四軌高切往下）　M3 = 沉下去（四軌音高往下一個八度）　M4 = 只留 1 軌（2–4 軌退掉）
    { "Perform", "Scene Hands", "t1_filtType=8 t2_filtType=8 t3_filtType=8 t4_filtType=8 t1_filtFreq=16000 t2_filtFreq=16000 t3_filtFreq=16000 t4_filtFreq=16000 dealRate=8 spread=0.5 dealDrift=0.3 dealSpace=0.3 m4.0=start mac1_amt1=1 m5.0=filtFreq mac2_amt1=-1 m6.0=pitch mac3_amt1=-0.5 m7.0=gain@2 mac4_amt1=-1 m7.1=gain@3 mac4_amt2=-1 m7.2=gain@4 mac4_amt3=-1" },
};

inline constexpr int kNumFactoryPresets = (int) (sizeof (kFactoryPresets) / sizeof (kFactoryPresets[0]));
}
