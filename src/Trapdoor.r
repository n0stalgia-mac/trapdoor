#include "Types.r"
#include "Processes.r"
#include "Dialogs.r"
#include "Finder.r"

resource 'STR#' (128) {
    {
        "trapdoor";
        "7177";
        "10.0.0.1";
        "7177";
    }
};

resource 'SIZE' (-1) {
    reserved,
    acceptSuspendResumeEvents,
    reserved,
    canBackground,
    doesActivateOnFGSwitch,
    backgroundAndForeground,
    dontGetFrontClicks,
    ignoreChildDiedEvents,
    is32BitCompatible,
    notHighLevelEventAware,
    onlyLocalHLEvents,
    notStationeryAware,
    dontUseTextEditServices,
    reserved,
    reserved,
    reserved,
    2048 * 1024,
    1024 * 1024
};

resource 'ALRT' (128) {
    {40, 20, 160, 400},
    128,
    {
        OK, visible, silent,
        OK, visible, silent,
        OK, visible, silent,
        OK, visible, silent
    },
    alertPositionMainScreen
};

resource 'DITL' (128) {
    {
        {90, 280, 110, 360},
        Button { enabled, "OK" };
        {16, 16, 80, 360},
        StaticText { disabled, "Trapdoor 1.0. Classic Mac remote control. Reverse-connects to 10.0.0.1 port 7177 unless STR# 128 says otherwise." };
    }
};

resource 'vers' (1) {
    0x01, 0x00, release, 0x00, verUS,
    "1.0",
    "1.0, Trapdoor"
};

resource 'vers' (2) {
    0x01, 0x00, release, 0x00, verUS,
    "1.0",
    "Trapdoor 1.0"
};

type 'TrDr' as 'STR ';

resource 'TrDr' (0) {
    "Trapdoor"
};

resource 'FREF' (128) {
    'APPL',
    0,
    ""
};

resource 'BNDL' (128) {
    'TrDr',
    0,
    {
        'ICN#', { 0, 128 },
        'FREF', { 0, 128 }
    }
};

data 'ICN#' (128) {
    $"00000000 00000000 07FFFFE0 04000020 04000020 04000020 04000020 04000020"
    $"07FFFFE0 04000020 04000020 04000020 04000020 04000020 04000020 04000020"
    $"04000020 04000020 04000020 04020020 04020020 04000020 04000020 04000020"
    $"07FFFFE0 00000000 00000000 00000000 00000000 00000000 00000000 00000000"
    $"00000000 00000000 07FFFFE0 07FFFFE0 07FFFFE0 07FFFFE0 07FFFFE0 07FFFFE0"
    $"07FFFFE0 07FFFFE0 07FFFFE0 07FFFFE0 07FFFFE0 07FFFFE0 07FFFFE0 07FFFFE0"
    $"07FFFFE0 07FFFFE0 07FFFFE0 07FFFFE0 07FFFFE0 07FFFFE0 07FFFFE0 07FFFFE0"
    $"07FFFFE0 00000000 00000000 00000000 00000000 00000000 00000000 00000000"
};
