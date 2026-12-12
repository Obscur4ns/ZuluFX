if (!hasInterface) exitWith {false};

ZuluFX_nativeBridgeAvailable=false;
ZuluFX_nativeRendererReady=false;
ZuluFX_nativeVersion="";
ZuluFX_nativeProtocol="";
ZuluFX_nativeStatus="";

private _ping="zulufx" callExtension "ping";

if (_ping isNotEqualTo "pong") exitWith {
    diag_log "ZuluFX Native | Bridge unavailable; existing SQF rendering remains active.";
    false
};

private _protocol="zulufx" callExtension "protocol";

if (_protocol isNotEqualTo "1") exitWith {
    diag_log format ["ZuluFX Native | Unsupported protocol: %1; existing SQF rendering remains active.",_protocol];
    false
};

ZuluFX_nativeBridgeAvailable=true;
ZuluFX_nativeProtocol=_protocol;
ZuluFX_nativeVersion="zulufx" callExtension "version";
ZuluFX_nativeStatus="zulufx" callExtension "status";

diag_log format [
    "ZuluFX Native | Bridge connected. Version=%1 Protocol=%2 Status=%3",
    ZuluFX_nativeVersion,
    ZuluFX_nativeProtocol,
    ZuluFX_nativeStatus
];

true
