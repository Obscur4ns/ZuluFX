// Early native bridge probe. Renderer changes are never enabled here.
// Optional development-mode graphics observation captures shader creations
// before the main menu. Production packages should set earlyObserver=0.
if (isDedicated) exitWith {};

private _ping = "zulufx" callExtension "ping";
if (_ping isNotEqualTo "pong") exitWith {
    diag_log "ZuluFX Native | preStart: bridge unavailable (SQF fallback remains active).";
};

private _protocol = "zulufx" callExtension "protocol";
if (_protocol isNotEqualTo "1") exitWith {
    diag_log format [
        "ZuluFX Native | preStart: unsupported protocol %1 (SQF fallback remains active).",
        _protocol
    ];
};

private _version = "zulufx" callExtension "version";
diag_log format [
    "ZuluFX Native | preStart: connected, version=%1, protocol=%2.",
    _version,
    _protocol
];

if (getNumber (configFile >> "ZuluFX_NativeDevelopment" >> "earlyObserver") != 1) exitWith {
    diag_log "ZuluFX Native | preStart: early observer disabled.";
};

if !(_version in ["0.5.1","0.5.2","0.5.3","0.5.4","0.5.5","0.5.6","0.5.7","0.6.0","0.6.1","0.6.2","0.6.3","0.6.4","0.6.5","0.6.6","0.6.7"]) exitWith {
    diag_log format [
        "ZuluFX Native | preStart: unsupported observer version %1 (requires 0.5.1 through 0.6.7).",
        _version
    ];
};

private _result = "zulufx" callExtension "observer-start";
diag_log format [
    "ZuluFX Native | preStart: observer-start=%1.",
    _result
];
