// cheat_table.inc -- PC cheat word -> PS2 cheat index -> PS2 button sequence (GTA SA PS2 SLUS-20946 v3.00)
// Made 12-16 from public PC and PS2 cheat lists; every row is hash-verified (research scripts are not shipped):
//   * word: JAMCRC(reverse(upper(word))) found in PC 1.0 m_aCheatHashKeys (0x8A5CC8), first match = PC index
//   * buttons: JAMCRC(reverse(chars)) == PS2 m_aCheatHashKeys[index] (0x64ADC0), first match, and no
//     earlier match while the sequence is being entered.
// Buttons are in press order (first element = first press). Bit values = active-high DualShock 2 report
// word (report byte 2 | byte 3 << 8), same as kPadBtn* in ps2xRuntime Pad.cpp.
// Expects these names to be defined before inclusion, e.g.:
//   enum : uint16_t { SELECT=0x0001, L3=0x0002, R3=0x0004, START=0x0008, UP=0x0010, RIGHT=0x0020, DOWN=0x0040,
//                     LEFT=0x0080, L2=0x0100, R2=0x0200, L1=0x0400, R1=0x0800, TRIANGLE=0x1000, CIRCLE=0x2000,
//                     CROSS=0x4000, SQUARE=0x8000 };
// PS2 cheat-string chars (DoCheats 0x59D6D0): T=TRIANGLE C=CIRCLE X=CROSS S=SQUARE U/D/L/R=D-pad 1=L1 2=L2 3=R1 4=R2
// Excluded (PC-only): BMTPWHR / NOONECANSTOPUS (PC idx 77 = recruit anyone AK-47, flag 77; no PS2 cheat sets it).
struct PcCheatWord { const char *word; uint8_t index; uint8_t len; uint16_t buttons[12]; };
static const PcCheatWord kPcCheatWords[] = {
    { "LXGIWYL",                  0, 12, { R1, R2, L1, R2, LEFT, DOWN, RIGHT, UP, LEFT, DOWN, RIGHT, UP } },  // PC idx 0; PS2 hash 518BAD1E; Weapon set 1
    { "THUGSARMOURY",             0, 12, { R1, R2, L1, R2, LEFT, DOWN, RIGHT, UP, LEFT, DOWN, RIGHT, UP } },  // alias of LXGIWYL
    { "KJKSZPJ",                  1, 12, { R1, R2, L1, R2, LEFT, DOWN, RIGHT, UP, LEFT, DOWN, DOWN, LEFT } },  // PC idx 1; PS2 hash 867974FB; Weapon set 2
    { "PROFESSIONALSKIT",         1, 12, { R1, R2, L1, R2, LEFT, DOWN, RIGHT, UP, LEFT, DOWN, DOWN, LEFT } },  // alias of KJKSZPJ
    { "UZUMYMW",                  2, 12, { R1, R2, L1, R2, LEFT, DOWN, RIGHT, UP, LEFT, DOWN, DOWN, DOWN } },  // PC idx 2; PS2 hash 80750205; Weapon set 3
    { "NUTTERSTOYS",              2, 12, { R1, R2, L1, R2, LEFT, DOWN, RIGHT, UP, LEFT, DOWN, DOWN, DOWN } },  // alias of UZUMYMW
    { "HESOYAM",                  3, 12, { R1, R2, L1, CROSS, LEFT, DOWN, RIGHT, UP, LEFT, DOWN, RIGHT, UP } },  // PC idx 3; PS2 hash 207BE5A5; Health, armor, $250k
    { "INEEDSOMEHELP",            3, 12, { R1, R2, L1, CROSS, LEFT, DOWN, RIGHT, UP, LEFT, DOWN, RIGHT, UP } },  // alias of HESOYAM
    { "OSRBLHH",                  4, 10, { R1, R1, CIRCLE, R2, LEFT, RIGHT, LEFT, RIGHT, LEFT, RIGHT } },  // PC idx 4; PS2 hash 97F19EA4; Wanted level +2
    { "TURNUPTHEHEAT",            4, 10, { R1, R1, CIRCLE, R2, LEFT, RIGHT, LEFT, RIGHT, LEFT, RIGHT } },  // alias of OSRBLHH
    { "ASNAEB",                   5, 10, { R1, R1, CIRCLE, R2, UP, DOWN, UP, DOWN, UP, DOWN } },  // PC idx 5; PS2 hash 4DCF6EE5; Clear wanted level
    { "TURNDOWNTHEHEAT",          5, 10, { R1, R1, CIRCLE, R2, UP, DOWN, UP, DOWN, UP, DOWN } },  // alias of ASNAEB
    { "AFZLLQLL",                 6,  8, { R2, CROSS, L1, L1, L2, L2, L2, TRIANGLE } },  // PC idx 6; PS2 hash D8F6171B; Sunny weather
    { "PLEASANTLYWARM",           6,  8, { R2, CROSS, L1, L1, L2, L2, L2, TRIANGLE } },  // alias of AFZLLQLL
    { "ICIKPYH",                  7,  8, { R2, CROSS, L1, L1, L2, L2, L2, DOWN } },  // PC idx 7; PS2 hash A44D2630; Very sunny weather
    { "TOODAMNHOT",               7,  8, { R2, CROSS, L1, L1, L2, L2, L2, DOWN } },  // alias of ICIKPYH
    { "ALNSFMZO",                 8,  8, { R2, CROSS, L1, L1, L2, L2, L2, SQUARE } },  // PC idx 8; PS2 hash D2331E02; Overcast weather
    { "DULLDULLDAY",              8,  8, { R2, CROSS, L1, L1, L2, L2, L2, SQUARE } },  // alias of ALNSFMZO
    { "AUIFRVQS",                 9,  8, { R2, CROSS, L1, L1, L2, L2, L2, CIRCLE } },  // PC idx 9; PS2 hash AE882F29; Rainy weather
    { "STAYINANDWATCHTV",         9,  8, { R2, CROSS, L1, L1, L2, L2, L2, CIRCLE } },  // alias of AUIFRVQS
    { "CFVFGMJ",                 10,  8, { R2, CROSS, L1, L1, L2, L2, L2, CROSS } },  // PC idx 10; PS2 hash 8F590254; Foggy weather
    { "CANTSEEWHEREIMGOING",     10,  8, { R2, CROSS, L1, L1, L2, L2, L2, CROSS } },  // alias of CFVFGMJ
    { "YSOHNUL",                 11, 12, { CIRCLE, CIRCLE, L1, SQUARE, L1, SQUARE, SQUARE, SQUARE, L1, TRIANGLE, CIRCLE, TRIANGLE } },  // PC idx 11; PS2 hash 6A171AC9; Faster clock
    { "TIMEJUSTFLIESBY",         11, 12, { CIRCLE, CIRCLE, L1, SQUARE, L1, SQUARE, SQUARE, SQUARE, L1, TRIANGLE, CIRCLE, TRIANGLE } },  // alias of YSOHNUL
    { "PPGWJHT",                 12,  7, { TRIANGLE, UP, RIGHT, DOWN, L2, L1, SQUARE } },  // PC idx 12; PS2 hash B4EDE50D; Faster gameplay
    { "SPEEDITUP",               12,  7, { TRIANGLE, UP, RIGHT, DOWN, L2, L1, SQUARE } },  // alias of PPGWJHT
    { "LIYOAAY",                 13,  7, { TRIANGLE, UP, RIGHT, DOWN, SQUARE, R2, R1 } },  // PC idx 13; PS2 hash CBC466A6; Slower gameplay
    { "SLOWITDOWN",              13,  7, { TRIANGLE, UP, RIGHT, DOWN, SQUARE, R2, R1 } },  // alias of LIYOAAY
    { "AJLOJYQY",                14,  9, { DOWN, LEFT, UP, LEFT, CROSS, R2, R1, L2, L1 } },  // PC idx 14; PS2 hash 7F9F9BE0; Peds attack each other, get golf club
    { "ROUGHNEIGHBOURHOOD",      14,  9, { DOWN, LEFT, UP, LEFT, CROSS, R2, R1, L2, L1 } },  // alias of AJLOJYQY
    { "BAGOWPG",                 15,  9, { DOWN, UP, UP, UP, CROSS, R2, R1, L2, L2 } },  // PC idx 15; PS2 hash F0031628; Bounty on your head (peds attack you)
    { "STOPPICKINGONME",         15,  9, { DOWN, UP, UP, UP, CROSS, R2, R1, L2, L2 } },  // alias of BAGOWPG
    { "FOOOXFT",                 16,  8, { R2, R1, CROSS, TRIANGLE, CROSS, TRIANGLE, UP, DOWN } },  // PC idx 16; PS2 hash 2A849202; Everyone is armed
    { "SURROUNDEDBYNUTTERS",     16,  8, { R2, R1, CROSS, TRIANGLE, CROSS, TRIANGLE, UP, DOWN } },  // alias of FOOOXFT
    { "AIWPRTON",                17, 12, { CIRCLE, CIRCLE, L1, CIRCLE, CIRCLE, CIRCLE, L1, L2, R1, TRIANGLE, CIRCLE, TRIANGLE } },  // PC idx 17; PS2 hash 9454290D; Spawn Rhino
    { "TIMETOKICKASS",           17, 12, { CIRCLE, CIRCLE, L1, CIRCLE, CIRCLE, CIRCLE, L1, L2, R1, TRIANGLE, CIRCLE, TRIANGLE } },  // alias of AIWPRTON
    { "CQZIJMB",                 18, 10, { DOWN, R1, CIRCLE, L2, L2, CROSS, R1, L1, LEFT, LEFT } },  // PC idx 18; PS2 hash E6A1EEEE; Spawn Bloodring Banger
    { "OLDSPEEDDEMON",           18, 10, { DOWN, R1, CIRCLE, L2, L2, CROSS, R1, L1, LEFT, LEFT } },  // alias of CQZIJMB
    { "JQNTDMH",                 19,  8, { UP, RIGHT, RIGHT, L1, RIGHT, UP, SQUARE, L2 } },  // PC idx 19; PS2 hash E5BB7DE4; Spawn Rancher; NOTE: PC hash of JQNTDMH is 0; PC table idx19 hash is 0 and is the first zero entry
    { "PDNEJOH",                 20, 10, { R1, CIRCLE, R2, RIGHT, L1, L2, CROSS, CROSS, SQUARE, R1 } },  // PC idx 20; PS2 hash B1865C87; Spawn Hotring Racer A
    { "VROCKPOKEY",              20, 10, { R1, CIRCLE, R2, RIGHT, L1, L2, CROSS, CROSS, SQUARE, R1 } },  // alias of PDNEJOH
    { "NOTFORPUBLICROADS",       20, 10, { R1, CIRCLE, R2, RIGHT, L1, L2, CROSS, CROSS, SQUARE, R1 } },  // alias of PDNEJOH
    { "VPJTQWV",                 21, 10, { R2, L1, CIRCLE, RIGHT, L1, R1, RIGHT, UP, CIRCLE, R2 } },  // PC idx 21; PS2 hash D9606CB7; Spawn Hotring Racer B
    { "JUSTTRYANDSTOPME",        21, 10, { R2, L1, CIRCLE, RIGHT, L1, R1, RIGHT, UP, CIRCLE, R2 } },  // alias of VPJTQWV
    { "AQTBCODX",                22, 10, { DOWN, R2, DOWN, R1, L2, LEFT, R1, L1, LEFT, RIGHT } },  // PC idx 22; PS2 hash B533F81F; Spawn Romero
    { "WHERESTHEFUNERAL",        22, 10, { DOWN, R2, DOWN, R1, L2, LEFT, R1, L1, LEFT, RIGHT } },  // alias of AQTBCODX
    { "KRIJEBR",                 23,  9, { R2, UP, L2, LEFT, LEFT, R1, L1, CIRCLE, RIGHT } },  // PC idx 23; PS2 hash E3ECA2DD; Spawn Stretch
    { "CELEBRITYSTATUS",         23,  9, { R2, UP, L2, LEFT, LEFT, R1, L1, CIRCLE, RIGHT } },  // alias of KRIJEBR
    { "UBHYZHQ",                 24, 10, { CIRCLE, R1, CIRCLE, R1, LEFT, LEFT, R1, L1, CIRCLE, RIGHT } },  // PC idx 24; PS2 hash F8027C81; Spawn Trashmaster
    { "TRUEGRIME",               24, 10, { CIRCLE, R1, CIRCLE, R1, LEFT, LEFT, R1, L1, CIRCLE, RIGHT } },  // alias of UBHYZHQ
    { "RZHSUEW",                 25, 10, { CIRCLE, L1, UP, R1, L2, CROSS, R1, L1, CIRCLE, CROSS } },  // PC idx 25; PS2 hash 1B184F2B; Spawn Caddy
    { "18HOLES",                 25, 10, { CIRCLE, L1, UP, R1, L2, CROSS, R1, L1, CIRCLE, CROSS } },  // alias of RZHSUEW
    { "CPKTNWT",                 26, 12, { R2, L2, R1, L1, L2, R2, SQUARE, TRIANGLE, CIRCLE, TRIANGLE, L2, L1 } },  // PC idx 26; PS2 hash 09656C54; Blow up all cars
    { "ALLCARSGOBOOM",           26, 12, { R2, L2, R1, L1, L2, R2, SQUARE, TRIANGLE, CIRCLE, TRIANGLE, L2, L1 } },  // alias of CPKTNWT
    { "XICWMD",                  27,  7, { TRIANGLE, L1, TRIANGLE, R2, SQUARE, L1, L1 } },  // PC idx 27; PS2 hash 62B594B1; Invisible cars
    { "WHEELSONLYPLEASE",        27,  7, { TRIANGLE, L1, TRIANGLE, R2, SQUARE, L1, L1 } },  // alias of XICWMD
    { "PGGOMOY",                 28,  8, { TRIANGLE, R1, R1, LEFT, R1, L1, R2, L1 } },  // PC idx 28; PS2 hash C9B3A8FB; Perfect handling
    { "STICKLIKEGLUE",           28,  8, { TRIANGLE, R1, R1, LEFT, R1, L1, R2, L1 } },  // alias of PGGOMOY
    { "SZCMAWO",                 29, 10, { RIGHT, L2, DOWN, R1, LEFT, LEFT, R1, L1, L2, L1 } },  // PC idx 29; PS2 hash 53EE1352; Suicide
    { "GOODBYECRUELWORLD",       29, 10, { RIGHT, L2, DOWN, R1, LEFT, LEFT, R1, L1, L2, L1 } },  // alias of SZCMAWO
    { "ZEIIVG",                  30, 10, { RIGHT, R1, UP, L2, L2, LEFT, R1, L1, R1, R1 } },  // PC idx 30; PS2 hash BAC116E1; All green lights
    { "DONTTRYANDSTOPME",        30, 10, { RIGHT, R1, UP, L2, L2, LEFT, R1, L1, R1, R1 } },  // alias of ZEIIVG
    { "YLTEICZ",                 31, 12, { RIGHT, R2, UP, UP, R2, CIRCLE, SQUARE, R2, L1, RIGHT, DOWN, L1 } },  // PC idx 31; PS2 hash 8FA0B3BF; Aggressive drivers
    { "ALLDRIVERSARECRIMINALS",  31, 12, { RIGHT, R2, UP, UP, R2, CIRCLE, SQUARE, R2, L1, RIGHT, DOWN, L1 } },  // alias of YLTEICZ
    { "LLQPFBN",                 32, 10, { CIRCLE, L1, DOWN, L2, LEFT, CROSS, R1, L1, RIGHT, CIRCLE } },  // PC idx 32; PS2 hash 9C57938A; Pink traffic
    { "PINKISTHENEWCOOL",        32, 10, { CIRCLE, L1, DOWN, L2, LEFT, CROSS, R1, L1, RIGHT, CIRCLE } },  // alias of LLQPFBN
    { "IOWDLAC",                 33, 10, { CIRCLE, L2, UP, R1, LEFT, CROSS, R1, L1, LEFT, CIRCLE } },  // PC idx 33; PS2 hash 7620F788; Black traffic
    { "SOLONGASITSBLACK",        33, 10, { CIRCLE, L2, UP, R1, LEFT, CROSS, R1, L1, LEFT, CIRCLE } },  // alias of IOWDLAC
    { "AFSNMSMW",                35, 10, { R2, CIRCLE, UP, L1, RIGHT, R1, RIGHT, UP, SQUARE, TRIANGLE } },  // PC idx 35; PS2 hash 56E4BB70; Boats fly
    { "FLYINGFISH",              35, 10, { R2, CIRCLE, UP, L1, RIGHT, R1, RIGHT, UP, SQUARE, TRIANGLE } },  // alias of AFSNMSMW
    { "BTCDBCB",                 36,  8, { TRIANGLE, UP, UP, LEFT, RIGHT, SQUARE, CIRCLE, DOWN } },  // PC idx 36; PS2 hash 9A5F52B5; Max fat
    { "WHOATEALLTHEPIES",        36,  8, { TRIANGLE, UP, UP, LEFT, RIGHT, SQUARE, CIRCLE, DOWN } },  // alias of BTCDBCB
    { "JYSDSOD",                 37,  8, { TRIANGLE, UP, UP, LEFT, RIGHT, SQUARE, CIRCLE, LEFT } },  // PC idx 37; PS2 hash 49BA4900; Max muscle
    { "BUFFMEUP",                37,  8, { TRIANGLE, UP, UP, LEFT, RIGHT, SQUARE, CIRCLE, LEFT } },  // alias of JYSDSOD
    { "KVGYZQK",                 38,  8, { TRIANGLE, UP, UP, LEFT, RIGHT, SQUARE, CIRCLE, RIGHT } },  // PC idx 38; PS2 hash 208B6A19; Skinny (min fat and muscle)
    { "LEANANDMEAN",             38,  8, { TRIANGLE, UP, UP, LEFT, RIGHT, SQUARE, CIRCLE, RIGHT } },  // alias of KVGYZQK
    { "ASBHGRB",                 39, 10, { L1, CIRCLE, TRIANGLE, L1, L1, SQUARE, L2, UP, DOWN, LEFT } },  // PC idx 39; PS2 hash 8644854E; Elvis is everywhere
    { "BLUESUEDESHOES",          39, 10, { L1, CIRCLE, TRIANGLE, L1, L1, SQUARE, L2, UP, DOWN, LEFT } },  // alias of ASBHGRB
    { "BGLUAWML",                40, 12, { CROSS, L1, UP, SQUARE, DOWN, CROSS, L2, TRIANGLE, DOWN, R1, L1, L1 } },  // PC idx 40; PS2 hash 51E41320; Peds attack you with weapons/rockets
    { "ATTACKOFTHEVILLAGEPEOPLE", 40, 12, { CROSS, L1, UP, SQUARE, DOWN, CROSS, L2, TRIANGLE, DOWN, R1, L1, L1 } },  // alias of BGLUAWML
    { "CIKGCGX",                 41, 10, { UP, UP, DOWN, DOWN, SQUARE, CIRCLE, L1, R1, TRIANGLE, DOWN } },  // PC idx 41; PS2 hash E89BF194; Beach party theme
    { "LIFESABEACH",             41, 10, { UP, UP, DOWN, DOWN, SQUARE, CIRCLE, L1, R1, TRIANGLE, DOWN } },  // alias of CIKGCGX
    { "MROEMZH",                 42, 10, { LEFT, RIGHT, RIGHT, RIGHT, LEFT, CROSS, DOWN, UP, SQUARE, RIGHT } },  // PC idx 42; PS2 hash C3CC20CF; Gang members everywhere
    { "ONLYHOMIESALLOWED",       42, 10, { LEFT, RIGHT, RIGHT, RIGHT, LEFT, CROSS, DOWN, UP, SQUARE, RIGHT } },  // alias of MROEMZH
    { "BIFBUZZ",                 43, 10, { L2, UP, R1, R1, LEFT, R1, R1, R2, RIGHT, DOWN } },  // PC idx 43; PS2 hash 9BC98FB7; Gangs control the streets
    { "BETTERSTAYINDOORS",       43, 10, { L2, UP, R1, R1, LEFT, R1, R1, R2, RIGHT, DOWN } },  // alias of BIFBUZZ
    { "AFPHULTL",                44,  9, { CROSS, CROSS, DOWN, R2, L2, CIRCLE, R1, CIRCLE, SQUARE } },  // PC idx 44; PS2 hash 21953B77; Ninja theme
    { "NINJATOWN",               44,  9, { CROSS, CROSS, DOWN, R2, L2, CIRCLE, R1, CIRCLE, SQUARE } },  // alias of AFPHULTL
    { "BEKKNQV",                 45,  9, { SQUARE, RIGHT, SQUARE, SQUARE, L2, CROSS, TRIANGLE, CROSS, TRIANGLE } },  // PC idx 45; PS2 hash 9180B0BD; Slut magnet
    { "LOVECONQUERSALL",         45,  9, { SQUARE, RIGHT, SQUARE, SQUARE, L2, CROSS, TRIANGLE, CROSS, TRIANGLE } },  // alias of BEKKNQV
    { "BGKGTJH",                 46, 12, { L2, RIGHT, L1, UP, CROSS, L1, L2, R2, R1, L1, L1, L1 } },  // PC idx 46; PS2 hash 12D165A9; Traffic is cheap cars
    { "EVERYONEISPOOR",          46, 12, { L2, RIGHT, L1, UP, CROSS, L1, L2, R2, R1, L1, L1, L1 } },  // alias of BGKGTJH
    { "GUSNHDE",                 47, 10, { UP, L1, R1, UP, RIGHT, UP, CROSS, L2, CROSS, L1 } },  // PC idx 47; PS2 hash 9C2E6D4E; Traffic is fast cars
    { "EVERYONEISRICH",          47, 10, { UP, L1, R1, UP, RIGHT, UP, CROSS, L2, CROSS, L1 } },  // alias of GUSNHDE
    { "RIPAZHA",                 48,  9, { SQUARE, DOWN, L2, UP, L1, CIRCLE, UP, CROSS, LEFT } },  // PC idx 48; PS2 hash 7EB898F4; Cars fly
    { "CHITTYCHITTYBANGBANG",    48,  9, { SQUARE, DOWN, L2, UP, L1, CIRCLE, UP, CROSS, LEFT } },  // alias of RIPAZHA
    { "JHJOECW",                 49, 12, { TRIANGLE, SQUARE, CIRCLE, CIRCLE, SQUARE, CIRCLE, CIRCLE, L1, L2, L2, R1, R2 } },  // PC idx 49; PS2 hash 825A0D49; Huge bunny hop
    { "CJPHONEHOME",             49, 12, { TRIANGLE, SQUARE, CIRCLE, CIRCLE, SQUARE, CIRCLE, CIRCLE, L1, L2, L2, R1, R2 } },  // alias of JHJOECW
    { "JUMPJET",                 50,  9, { TRIANGLE, TRIANGLE, SQUARE, CIRCLE, CROSS, L1, L1, DOWN, UP } },  // PC idx 50; PS2 hash 103FB71C; Spawn Hydra
    { "KGGGDKP",                 51,  9, { TRIANGLE, TRIANGLE, SQUARE, CIRCLE, CROSS, L1, L2, DOWN, DOWN } },  // PC idx 51; PS2 hash 9A6CFBB3; Spawn Vortex
    { "IWANTTOHOVER",            51,  9, { TRIANGLE, TRIANGLE, SQUARE, CIRCLE, CROSS, L1, L2, DOWN, DOWN } },  // alias of KGGGDKP
    { "JCNRUAD",                 52, 10, { L1, L2, L2, UP, DOWN, DOWN, UP, R1, R2, R2 } },  // PC idx 52; PS2 hash 2A379A4D; Smash n Boom
    { "TOUCHMYCARYOUDIE",        52, 10, { L1, L2, L2, UP, DOWN, DOWN, UP, R1, R2, R2 } },  // alias of JCNRUAD
    { "COXEFGU",                 53, 12, { LEFT, TRIANGLE, R1, L1, UP, SQUARE, TRIANGLE, DOWN, CIRCLE, L2, L1, L1 } },  // PC idx 53; PS2 hash A6F8D057; All cars have nitro
    { "SPEEDFREAK",              53, 12, { LEFT, TRIANGLE, R1, L1, UP, SQUARE, TRIANGLE, DOWN, CIRCLE, L2, L1, L1 } },  // alias of COXEFGU
    { "BSXSGGC",                 54, 10, { SQUARE, R2, DOWN, DOWN, LEFT, DOWN, LEFT, LEFT, L2, CROSS } },  // PC idx 54; PS2 hash 688F9533; Cars float away when hit
    { "BUBBLECARS",              54, 10, { SQUARE, R2, DOWN, DOWN, LEFT, DOWN, LEFT, LEFT, L2, CROSS } },  // alias of BSXSGGC
    { "XJVSNAJ",                 55,  9, { SQUARE, L1, R1, RIGHT, CROSS, UP, L1, LEFT, LEFT } },  // PC idx 55; PS2 hash 7640E454; Always midnight
    { "NIGHTPROWLER",            55,  9, { SQUARE, L1, R1, RIGHT, CROSS, UP, L1, LEFT, LEFT } },  // alias of XJVSNAJ
    { "OFVIAC",                  56, 10, { LEFT, LEFT, L2, R1, RIGHT, SQUARE, SQUARE, L1, L2, CROSS } },  // PC idx 56; PS2 hash C3359459; Orange sky, time 21:00
    { "DONTBRINGONTHENIGHT",     56, 10, { LEFT, LEFT, L2, R1, RIGHT, SQUARE, SQUARE, L1, L2, CROSS } },  // alias of OFVIAC
    { "MGHXYRM",                 57, 10, { R2, TRIANGLE, R2, TRIANGLE, CIRCLE, CIRCLE, LEFT, RIGHT, UP, UP } },  // PC idx 57; PS2 hash E1D4D60D; Thunderstorm
    { "SCOTTISHSUMMER",          57, 10, { R2, TRIANGLE, R2, TRIANGLE, CIRCLE, CIRCLE, LEFT, RIGHT, UP, UP } },  // alias of MGHXYRM
    { "CWJXUOC",                 58, 10, { UP, DOWN, L1, L1, L2, L2, L1, L2, R1, R2 } },  // PC idx 58; PS2 hash D354C163; Sandstorm
    { "SANDINMYEARS",            58, 10, { UP, DOWN, L1, L1, L2, L2, L1, L2, R1, R2 } },  // alias of CWJXUOC
    { "LFGMHAL",                 60, 11, { UP, UP, TRIANGLE, TRIANGLE, UP, UP, LEFT, RIGHT, SQUARE, R2, R2 } },  // PC idx 60; PS2 hash ED0309C6; Mega jump
    { "KANGAROO",                60, 11, { UP, UP, TRIANGLE, TRIANGLE, UP, UP, LEFT, RIGHT, SQUARE, R2, R2 } },  // alias of LFGMHAL
    { "BAGUVIX",                 61, 10, { DOWN, CROSS, RIGHT, LEFT, RIGHT, R1, RIGHT, DOWN, UP, TRIANGLE } },  // PC idx 61; PS2 hash F0C6272D; Infinite health
    { "NOONECANHURTME",          61, 10, { DOWN, CROSS, RIGHT, LEFT, RIGHT, R1, RIGHT, DOWN, UP, TRIANGLE } },  // alias of BAGUVIX
    { "CAINEMVHZC",              61, 10, { DOWN, CROSS, RIGHT, LEFT, RIGHT, R1, RIGHT, DOWN, UP, TRIANGLE } },  // alias of BAGUVIX
    { "CVWKXAM",                 62,  9, { DOWN, LEFT, L1, DOWN, DOWN, R2, DOWN, L2, DOWN } },  // PC idx 62; PS2 hash C31EC24F; Infinite oxygen
    { "MANFROMATLANTIS",         62,  9, { DOWN, LEFT, L1, DOWN, DOWN, R2, DOWN, L2, DOWN } },  // alias of CVWKXAM
    { "AIYPWZQP",                63, 11, { LEFT, RIGHT, L1, L2, R1, R2, R2, UP, DOWN, RIGHT, L1 } },  // PC idx 63; PS2 hash F3EFA85F; Parachute
    { "LETSGOBASEJUMPING",       63, 11, { LEFT, RIGHT, L1, L2, R1, R2, R2, UP, DOWN, RIGHT, L1 } },  // alias of AIYPWZQP
    { "YECGAA",                  64, 10, { LEFT, RIGHT, L1, L2, R1, R2, UP, DOWN, LEFT, RIGHT } },  // PC idx 64; PS2 hash B40E31E5; Jetpack
    { "ROCKETMAN",               64, 10, { LEFT, RIGHT, L1, L2, R1, R2, UP, DOWN, LEFT, RIGHT } },  // alias of YECGAA
    { "AEZAKMI",                 65,  8, { CIRCLE, RIGHT, CIRCLE, RIGHT, LEFT, SQUARE, TRIANGLE, UP } },  // PC idx 65; PS2 hash 331804CD; Never wanted; NOTE: PC 1.0 also clears the wanted level when toggling (func 0x4396C0); PS2 only toggles flag 65
    { "IDOASIPLEASE",            65,  8, { CIRCLE, RIGHT, CIRCLE, RIGHT, LEFT, SQUARE, TRIANGLE, UP } },  // alias of AEZAKMI
    { "TESTEDUCATIONALSKILLS",   65,  8, { CIRCLE, RIGHT, CIRCLE, RIGHT, LEFT, SQUARE, TRIANGLE, UP } },  // alias of AEZAKMI
    { "IFIRSTDOZ",               65,  8, { CIRCLE, RIGHT, CIRCLE, RIGHT, LEFT, SQUARE, TRIANGLE, UP } },  // alias of AEZAKMI
    { "LJSPQK",                  66,  8, { CIRCLE, RIGHT, CIRCLE, RIGHT, LEFT, SQUARE, CROSS, DOWN } },  // PC idx 66; PS2 hash 44A95F0C; Six-star wanted level
    { "BRINGITON",               66,  8, { CIRCLE, RIGHT, CIRCLE, RIGHT, LEFT, SQUARE, CROSS, DOWN } },  // alias of LJSPQK
    { "IAVENJQ",                 67,  9, { UP, LEFT, CROSS, TRIANGLE, R1, CIRCLE, CIRCLE, CIRCLE, L2 } },  // PC idx 67; PS2 hash C58051F4; Mega punch
    { "STINGLIKEABEE",           67,  9, { UP, LEFT, CROSS, TRIANGLE, R1, CIRCLE, CIRCLE, CIRCLE, L2 } },  // alias of IAVENJQ
    { "AEDUWNV",                 68,  9, { SQUARE, L2, R1, TRIANGLE, UP, SQUARE, L2, UP, CROSS } },  // PC idx 68; PS2 hash F5FFEC07; Never hungry
    { "IAMNEVERHUNGRY",          68,  9, { SQUARE, L2, R1, TRIANGLE, UP, SQUARE, L2, UP, CROSS } },  // alias of AEDUWNV
    { "IOJUFZN",                 69, 12, { L2, RIGHT, L1, TRIANGLE, RIGHT, RIGHT, R1, L1, RIGHT, L1, L1, L1 } },  // PC idx 69; PS2 hash CB32F7AE; Riot mode
    { "STATEOFEMERGENCY",        69, 12, { L2, RIGHT, L1, TRIANGLE, RIGHT, RIGHT, R1, L1, RIGHT, L1, L1, L1 } },  // alias of IOJUFZN
    { "PRIEBJ",                  70,  9, { TRIANGLE, TRIANGLE, L1, SQUARE, SQUARE, CIRCLE, SQUARE, DOWN, CIRCLE } },  // PC idx 70; PS2 hash F9BC0421; Funhouse theme
    { "CRAZYTOWN",               70,  9, { TRIANGLE, TRIANGLE, L1, SQUARE, SQUARE, CIRCLE, SQUARE, DOWN, CIRCLE } },  // alias of PRIEBJ
    { "MUNASEF",                 71,  9, { CROSS, CROSS, SQUARE, R1, L1, CROSS, DOWN, LEFT, CROSS } },  // PC idx 71; PS2 hash F9205C67; Adrenaline mode
    { "TAKEACHILLPILL",          71,  9, { CROSS, CROSS, SQUARE, R1, L1, CROSS, DOWN, LEFT, CROSS } },  // alias of MUNASEF
    { "ANOSEONGLASS",            71,  9, { CROSS, CROSS, SQUARE, R1, L1, CROSS, DOWN, LEFT, CROSS } },  // alias of MUNASEF
    { "WANRLTW",                 72, 12, { L1, R1, SQUARE, R1, LEFT, R2, R1, LEFT, SQUARE, DOWN, L1, L1 } },  // PC idx 72; PS2 hash F24C377C; Infinite ammo, no reload
    { "FULLCLIP",                72, 12, { L1, R1, SQUARE, R1, LEFT, R2, R1, LEFT, SQUARE, DOWN, L1, L1 } },  // alias of WANRLTW
    { "OUIQDMW",                 73, 10, { UP, UP, SQUARE, L2, RIGHT, CROSS, R1, DOWN, R2, CIRCLE } },  // PC idx 73; PS2 hash 646273B4; Full weapon aiming while driving
    { "IWANNADRIVEBY",           73, 10, { UP, UP, SQUARE, L2, RIGHT, CROSS, R1, DOWN, R2, CIRCLE } },  // alias of OUIQDMW
    { "THGLOJ",                  74,  9, { CROSS, DOWN, UP, R2, DOWN, TRIANGLE, L1, TRIANGLE, LEFT } },  // PC idx 74; PS2 hash 20DF2C9A; Reduced traffic
    { "GHOSTTOWN",               74,  9, { CROSS, DOWN, UP, R2, DOWN, TRIANGLE, L1, TRIANGLE, LEFT } },  // alias of THGLOJ
    { "FVTMNBZ",                 77, 12, { R1, R2, R2, R1, R2, R2, LEFT, LEFT, RIGHT, LEFT, LEFT, RIGHT } },  // PC idx 75; PS2 hash A3CFE345; Country vehicles and peds + Born 2 Truck outfit; NOTE: INDEX SHIFT: PC idx75 func 0x439F60 = PS2 idx77 func 0x5A0180 (both toggle flag 75 + outfit); PS2 idx75 is flag-75 toggle only
    { "HICKSVILLE",              77, 12, { R1, R2, R2, R1, R2, R2, LEFT, LEFT, RIGHT, LEFT, LEFT, RIGHT } },  // alias of FVTMNBZ
    { "SJMAHPE",                 76,  9, { DOWN, SQUARE, UP, R2, R2, UP, RIGHT, RIGHT, UP } },  // PC idx 76; PS2 hash 7F816CFC; Recruit anyone (9mm)
    { "WANNABEINMYGANG",         76,  9, { DOWN, SQUARE, UP, R2, R2, UP, RIGHT, RIGHT, UP } },  // alias of SJMAHPE
    { "ZSOXFSQ",                 78, 10, { R2, R2, R2, CROSS, L2, L1, R2, L1, DOWN, CROSS } },  // PC idx 78; PS2 hash 83018331; Recruit anyone (rockets)
    { "ROCKETMAYHEM",            78, 10, { R2, R2, R2, CROSS, L2, L1, R2, L1, DOWN, CROSS } },  // alias of ZSOXFSQ
    { "OGXSDAG",                 79, 12, { L1, R1, TRIANGLE, DOWN, R2, CROSS, L1, UP, L2, L2, L1, L1 } },  // PC idx 79; PS2 hash F35B86E2; Max respect
    { "WORSHIPME",               79, 12, { L1, R1, TRIANGLE, DOWN, R2, CROSS, L1, UP, L2, L2, L1, L1 } },  // alias of OGXSDAG
    { "EHIBXQS",                 80, 12, { CIRCLE, TRIANGLE, TRIANGLE, UP, CIRCLE, R1, L2, UP, TRIANGLE, L1, L1, L1 } },  // PC idx 80; PS2 hash 532EC19E; Max sex appeal
    { "HELLOLADIES",             80, 12, { CIRCLE, TRIANGLE, TRIANGLE, UP, CIRCLE, R1, L2, UP, TRIANGLE, L1, L1, L1 } },  // alias of EHIBXQS
    { "VKYPQCF",                 81,  9, { UP, CROSS, TRIANGLE, CROSS, TRIANGLE, CROSS, SQUARE, R2, RIGHT } },  // PC idx 81; PS2 hash 77C91C9B; Taxis have nitro + L3 hop (PS2 effect); NOTE: EFFECT DIFFERS: PC 1.0 idx81 func 0x439930 sets stat 22 (stamina) to 1000; PS2 idx81 func 0x5A02B0 toggles flag 91 (taxi nitro). No PS2 stamina cheat
    { "NCSGDAG",                 82, 12, { DOWN, SQUARE, CROSS, LEFT, R1, R2, LEFT, DOWN, DOWN, L1, L1, L1 } },  // PC idx 82; PS2 hash E2512B4E; Hitman level, all weapons
    { "PROFESSIONALKILLER",      82, 12, { DOWN, SQUARE, CROSS, LEFT, R1, R2, LEFT, DOWN, DOWN, L1, L1, L1 } },  // alias of NCSGDAG
    { "QUEWSOD",                 82, 12, { DOWN, SQUARE, CROSS, LEFT, R1, R2, LEFT, DOWN, DOWN, L1, L1, L1 } },  // alias of NCSGDAG
    { "VQIMAHA",                 83, 12, { SQUARE, L2, CROSS, R1, L2, L2, LEFT, R1, RIGHT, L1, L1, L1 } },  // PC idx 83; PS2 hash BC4E2D7A; Max vehicle skills
    { "NATURALTALENT",           83, 12, { SQUARE, L2, CROSS, R1, L2, L2, LEFT, R1, RIGHT, L1, L1, L1 } },  // alias of VQIMAHA
    { "OHDUDE",                  84, 12, { CIRCLE, CROSS, L1, CIRCLE, CIRCLE, L1, CIRCLE, R1, R2, L2, L1, L1 } },  // PC idx 84; PS2 hash 62F26615; Spawn Hunter
    { "AKJJYGLC",                85, 11, { LEFT, LEFT, DOWN, DOWN, UP, UP, SQUARE, CIRCLE, TRIANGLE, R1, R2 } },  // PC idx 85; PS2 hash F96D57D3; Spawn Quad
    { "FOURWHEELFUN",            85, 11, { LEFT, LEFT, DOWN, DOWN, UP, UP, SQUARE, CIRCLE, TRIANGLE, R1, R2 } },  // alias of AKJJYGLC
    { "AMOMHRER",                86, 12, { R1, UP, LEFT, RIGHT, R2, UP, RIGHT, SQUARE, RIGHT, L2, L1, L1 } },  // PC idx 86; PS2 hash D5791CE1; Spawn Tanker + trailer
    { "HITTHEROADJACK",          86, 12, { R1, UP, LEFT, RIGHT, R2, UP, RIGHT, SQUARE, RIGHT, L2, L1, L1 } },  // alias of AMOMHRER
    { "EEGCYXT",                 87, 10, { R2, L1, L1, RIGHT, RIGHT, UP, UP, CROSS, L1, LEFT } },  // PC idx 87; PS2 hash EB433433; Spawn Dozer
    { "ITSALLBULL",              87, 10, { R2, L1, L1, RIGHT, RIGHT, UP, UP, CROSS, L1, LEFT } },  // alias of EEGCYXT
    { "URKQSRK",                 88, 12, { CIRCLE, UP, L1, L2, DOWN, R1, L1, L1, LEFT, LEFT, CROSS, TRIANGLE } },  // PC idx 88; PS2 hash FA760386; Spawn Stunt plane
    { "FLYINGTOSTUNT",           88, 12, { CIRCLE, UP, L1, L2, DOWN, R1, L1, L1, LEFT, LEFT, CROSS, TRIANGLE } },  // alias of URKQSRK
    { "AGBDLCID",                89, 12, { RIGHT, UP, R1, R1, R1, DOWN, TRIANGLE, TRIANGLE, CROSS, CIRCLE, L1, L1 } },  // PC idx 89; PS2 hash ACE1A711; Spawn Monster
    { "MONSTERMASH",             89, 12, { RIGHT, UP, R1, R1, R1, DOWN, TRIANGLE, TRIANGLE, CROSS, CIRCLE, L1, L1 } },  // alias of AGBDLCID
};
