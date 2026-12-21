// Resource and control identifiers shared by LiteClip.rc and the UI code.
#pragma once

#define IDI_APP                 1

#define IDD_HOTKEY              101
#define IDD_GAMES               102
#define IDD_APPVOLUMES          103

// Main window controls
#define IDC_STATUS              1000
#define IDC_TOGGLE              1001
#define IDC_SAVE                1002
#define IDC_OPEN_FOLDER         1003
#define IDC_GALLERY             1009
#define IDC_PAUSE               1004
#define IDC_STATUS_DETAIL       1005
#define IDC_REPLAY              1006
#define IDC_ENCODER             1007
#define IDC_NOTICE              1008
#define IDC_MODE                1010
#define IDC_DISPLAY             1011
#define IDC_GAMES               1012
#define IDC_PAUSE_UNFOCUSED     1013
#define IDC_RESOLUTION          1020
#define IDC_FPS                 1021
#define IDC_BITRATE             1022
#define IDC_DURATION            1023
#define IDC_DURATION_MIN        1024
#define IDC_DURATION_SEC        1028
#define IDC_DURATION_MIN_LABEL  1029
#define IDC_DURATION_SEC_LABEL  1034
#define IDC_DISK_BUFFER         1025
#define IDC_SOFTWARE            1026
#define IDC_BUDGET              1027
#define IDC_AUDIO               1030
#define IDC_OTHER_AUDIO         1031
#define IDC_MIC                 1032
#define IDC_MIC_DEVICE          1033
#define IDC_FOLDER              1040
#define IDC_BROWSE              1041
#define IDC_HOTKEY_LABEL        1042
#define IDC_HOTKEY_CHANGE       1043
#define IDC_STARTUP             1050
#define IDC_CLOSE_TRAY          1051
#define IDC_SAVE_SOUND          1052
#define IDC_SAVE_SOUND_FILE     1053
#define IDC_SAVE_SOUND_CHOOSE   1054
#define IDC_SAVE_SOUND_TEST     1055

// Hotkey dialog
#define IDC_HK_CONTROL          1101
#define IDC_HK_MESSAGE          1102
#define IDC_HK_DEFAULT          1103

// Games dialog
#define IDC_GAMES_LIST          1201
#define IDC_GAMES_ADD           1202
#define IDC_GAMES_IGNORE        1203
#define IDC_GAMES_REMOVE        1204
#define IDC_GAMES_NOTE          1205

// App volumes dialog
#define IDC_AV_NOTE             1301
#define IDC_AV_LIST             1302
#define IDC_AV_ADD              1303
#define IDC_AV_SLIDER           1304
#define IDC_AV_PCT              1305
#define IDC_AV_MUTE             1306
#define IDC_AV_RESET            1307
#define IDC_AV_VOL_LABEL        1308
#define IDC_APP_VOLUMES         1035

// Clips window: gallery
#define IDC_CLIPS_SEARCH        3001
#define IDC_CLIPS_GAME          3002
#define IDC_CLIPS_SORT          3003
#define IDC_CLIPS_FAVORITES     3004
#define IDC_CLIPS_FOLDER        3005
#define IDC_CLIPS_GRID          3006
#define IDC_CLIPS_STATUS        3007
#define IDC_CLIPS_EDIT          3008
#define IDC_CLIPS_TITLE         3009
#define IDC_CLIPS_RENAME        3010

// Clips window: editor
#define IDC_ED_BACK             3101
#define IDC_ED_TITLE            3102
#define IDC_ED_QUALITY          3103
#define IDC_ED_EXPORT           3104
#define IDC_ED_EXPORT_AS        3105
#define IDC_ED_VIDEO            3106
#define IDC_ED_PLAY             3107
#define IDC_ED_PREV             3108
#define IDC_ED_NEXT             3109
#define IDC_ED_TIME             3110
#define IDC_ED_SPLIT            3111
#define IDC_ED_DELETE           3112
#define IDC_ED_UNDO             3113
#define IDC_ED_REDO             3114
#define IDC_ED_TIMELINE         3115
#define IDC_ED_INFO             3116
#define IDC_ED_PROGRESS         3117
#define IDC_ED_CANCEL           3118
#define IDC_ED_STATUS           3119
#define IDC_ED_SHOW             3120
#define IDC_ED_TRIM_START       3121
#define IDC_ED_TRIM_END         3122
#define IDC_ED_VIDEO_LABEL      3123
#define IDC_ED_TRACK_BASE       3200    // + 4 * track: on/off checkbox, volume slider, percent label

// Clips window menu commands
#define ID_CLIP_EDIT            3301
#define ID_CLIP_PLAY            3302
#define ID_CLIP_SHOW            3303
#define ID_CLIP_FAVORITE        3304
#define ID_CLIP_RENAME          3305
#define ID_CLIP_COPY            3306
#define ID_CLIP_DELETE          3307
#define ID_CLIP_SELECT_ALL      3308
#define IDC_CLIPS_DELETE        3011
#define IDC_ED_DELETE_CLIP      3124

// Tray menu
#define ID_TRAY_SAVE            2001
#define ID_TRAY_TOGGLE          2002
#define ID_TRAY_OPEN_FOLDER     2003
#define ID_TRAY_SHOW            2004
#define ID_TRAY_EXIT            2005
#define ID_TRAY_GALLERY         2006

#ifndef IDC_STATIC
#define IDC_STATIC              (-1)
#endif
