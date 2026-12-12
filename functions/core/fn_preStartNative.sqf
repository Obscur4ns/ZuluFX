// Early, read-only native bridge probe.
// preStart executes before the main menu; no GPU hooks are installed here.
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
    "ZuluFX Native | preStart: connected, version=%1, protocol=%2 (observer not started).",
    _version,
    _protocol
];
