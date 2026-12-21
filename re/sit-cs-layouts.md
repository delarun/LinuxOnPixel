# SIT layouts for circuit-switched voice (Pixel 10a, Exynos 5400 stock RIL)

Static analysis only (2026-12-21): `vendor.radio.protocol.sit.stream.so`
(builders/adapters, called "stream" below), `libsitril.so` (handlers, "ril"),
`libril_sitril.so` (HAL front end), `libsitril-audio.so`, `libgooglerilaudio.so`
from `factory/img/ril/`. Nothing was run. Addresses are ELF virtual addresses
as `llvm-objdump` prints them (Ghidra shows them +0x100000).

## Summary

1. **DIAL 0x0001 is 104 bytes**: call type u8 @0x0c (1 = GSM voice), u8 @0x0d
   (emergency category, 0 for normal), number length u8 @0x0e, ASCII number
   (82 bytes, '+' kept) @0x0f, TON u8 @0x61 (0x10 if the number starts with '+', else 0x20),
   NPI u8 @0x62 = 1, CLIR u8 @0x63 (0/1/2), 3 zero bytes, u8 @0x67 (ECC
   "normal routing" flag, 0 for normal). UUS is never encoded.
2. A normal CS call on GSM/UMTS/LTE RAT: stock sends `01 00 len number… 10|20 01 clir 00 00 00 00`.
   The handler doesn't gate on IMS registration, voice domain or voice operation.
3. **GET_CURRENT_CALLS 0x0000**: bare request; response u32 count @0x0c, records
   from 0x10, record size 327 (v1.1), 331 (v1.2: +audio quality) or 364 (v1.6:
   +forwarded number). The parser picks the version from total length = 16 + n·size.
4. HANGUP 0x0008 = u32 CP call index + u32 mode (1 single, 2 "multi"); ANSWER,
   0x0500, 0x0501, GET_LAST_CALL_FAIL_CAUSE, CALL_CONFIRM 0x000f, DTMF_STOP are bare headers.
   DTMF 0x0003 = len + 64-byte string; DTMF_START 0x0005 = `00 01 <digit>`.
5. IND_CALL_STATE_CHANGED and IND_CALL_RING are not parsed at all: stock just
   tells Android "call state changed" (and "ring"), and Android then polls GET_CURRENT_CALLS.
6. IND_CALL_PRESENT 0x0010 is forwarded to Android as bare OEM unsol 6003. **Stock never
   sends CALL_CONFIRM automatically and never enables the call-confirm feature
   (0x000e is never built)**. So the modem should confirm MT calls on its own (inferred).
7. Network: 0x070a takes Android's legacy network type almost 1:1 (0 GSM/WCDMA
   WCDMA-pref, 1 GSM only, 2 WCDMA only, 3 GSM/WCDMA auto, 9 LTE/GSM/WCDMA, 33
   NR/LTE/GSM/WCDMA → 37). `setAllowedNetworkTypesBitmap` (RIL 222) goes to
   0x074f with a SIT RAT bitmap (GSM-only 0x206, WCDMA-only 0x178, GSM+WCDMA 0x37e).
8. Audio: libsitril sends **no** 0x0axx message on call-state changes. Every SIT
   audio request comes from a RIL client request, which the audio HAL makes through `libsitril-audio`
   (SetAudioPath/SetAudioClock/SetMute/…) or which comes as an OEM request (WB-AMR capability).
   The RIL pushes call/RAT/codec info *to* the audio HAL (`libgooglerilaudio`).
9. USSD 0x0505 is 197 bytes: u8 session flag, u8 DCS (0x0f), u8 len, 182 bytes of
   GSM-7 packed text. IND 0x0510: u8 status, u8 DCS, u8 len, data.
10. SET_VOICE_OPERATION / SET_PREFERRED_CALL_CAPABILITY / SET_WB_CAPABILITY are
    only sent on OEM requests from outside the RIL. The CS dial path doesn't
    require them (whether the *modem* requires them is not visible statically).

Conventions as in `MODEM-SIT-RESEARCH.md`: **all offsets are absolute in the SIT
message, the header included** (request/response payload starts at 0x0c,
indication payload at 0x08). Little-endian, packed, fields often unaligned.
"Len" = total message length including the header. Every builder zero-fills
its whole buffer before filling fields (memset/`stp q0` of the full size), so
any field not listed is 0.

Confidence: **high** = read from builder/parser code; **medium** = code read, the
meaning inferred from names/Android conventions; **low** = inferred.

---

## 1. 0x0001 DIAL

Builder: `ProtocolCallBuilder::BuildDial(char*, ClirType, UusInfo&, CallType, unsigned, unsigned)`
stream 0x71460. Len **104 (0x68)**. Value conversions through
`ConvertRilDefineToSitDefine(int table, int v)` stream 0x71130, table
`SitRilValueTable` stream 0x94000 (12 tables × 172 bytes, pairs {sit, ril}).

| Off | Size | Field | Stock value / notes | Conf. |
|---|---|---|---|---|
| 0x0c | u8 | call type = table 4 (CallType) | RIL CallType 0 "gsm voice" → **1**; 1 → 3 (video); 2 "gsm emergency" → 4; 3 "cdma voice" → 10; 4 "cdma emergency" → 12 | high (mapping), medium (names: the strings "gsm voice"/"gsm emergency"/"cdma voice"/"cdma emergency" in the handlers) |
| 0x0d | u8 | 5th arg (uint, truncated) = **emergency service category** | DialHandler passes 0; EmergencyDialHandler passes the ECC category (`EmergencyNumberManager::GetEmergencyNumberCategory`) | high (code), medium (meaning) |
| 0x0e | u8 | number length | strlen, capped at 82 (0x52) | high |
| 0x0f | 82 | number, ASCII | copied verbatim, **'+' included**; zero-padded; the field ends at 0x60 | high |
| 0x61 | u8 | type of number | **0x10** if `number[0]=='+'`, else **0x20** (= TON in bits 4-6: 1 international / 2 national) | high (values), medium (meaning) |
| 0x62 | u8 | numbering plan | always **1** (ISDN/E.164) | high (value), medium (meaning) |
| 0x63 | u8 | CLIR = table 5 | 0 default (subscription), 1 invocation (hide), 2 suppression (show); identity | high |
| 0x64 | u16 | 0 | written as 0 explicitly; UUS is **never** encoded (the UusInfo& argument is unused) | high |
| 0x66 | u8 | 0 | | high |
| 0x67 | u8 | 6th arg (uint, truncated) | 0 for DialHandler; EmergencyDialHandler passes `IsNwPlmnAllowedNormalRoutingEccUnderFDN()` when the voice reg state is 1 or 5, else 0 ("eCallui" in its log) | high (code), low (meaning) |

Response: header only (DialHandler::OnResponse ril 0x17a7c0 reads only the error code).

**What stock passes for a normal call** (`DialHandler::OnRequest` ril 0x17a4d0;
handler for internal msg 0x3eb, `CscHandlerFactory::OnLoad` ril 0x17f560):
- CallType is chosen from a RIL context property holding the voice radio
  technology: values 4-8 and 12-13 (IS-95/1x/EVDO/eHRPD) → 3 "cdma voice";
  everything else, GSM/UMTS/HSPA/LTE/NR included → **0 "gsm voice" → SIT 1**.
- CLIR: from the request; if 0, `ClirInfo::GetClirAoc()` (the stored +CLIR setting).
- 5th and 6th args: **literal 0, 0**.
- Sent with a 5 s timeout. **No check** of IMS registration, voice domain, VoPS
  or SET_VOICE_OPERATION state in DialHandler (high). The IMS path (AIMS_DIAL)
  is a separate service; the choice CS vs IMS is made above the RIL (Android/IMS stack).

So for a plain call to `+79991234567` with default CLIR the payload (from 0x0c) is
`01 00 0c "+79991234567" <70 zero bytes> 10 01 00 00 00 00 00`.

Emergency (`EmergencyDialHandler::OnRequest` ril 0x17aa10): CallType 2 (→4) when
routed as emergency, 0 (→1) for "normal routing" ECC, 4 (→12) on CDMA RATs;
may defer the dial until registration (`EmergencyCallHelper::NeedToWaitRegi`).

---

## 2. 0x0000 GET_CURRENT_CALLS

Request: bare header, len 12 (`BuildGetCallList` stream 0x71400). High.

Response parser: `ProtocolGetCurrentCallAdapter` (stream 0x40310-0x411a0:
`GetCallNum`, `HasValidLength`, `GetCallInfo`, `GetCallInfoV1_1/_2/_6`,
`SetCallInfo<sit_call_info_type_v1_1>` 0x408f0). Consumer:
`GetCurrentCallListHandler::OnResponse` ril 0x179a20 / `BuildCallListResponse` ril 0x1790e0.

| Off | Size | Field | Conf. |
|---|---|---|---|
| 0x0c | u32 | number of call records n (the parser reads at most 9) | high |
| 0x10 | n × size | records | high |

Valid total lengths: `16 + n·327` (v1.1), `16 + n·331` (v1.2), `16 + n·364` (v1.6).
Anything else makes HasValidLength fail. Record offsets below are **relative to
the record start** (record i starts at `0x10 + i·size`):

| Rec off | Size | Field | Notes | Conf. |
|---|---|---|---|---|
| +0x00 | u8 | call state | table 0, identity: 0 ACTIVE, 1 HOLDING, 2 DIALING, 3 ALERTING, 4 INCOMING, 5 WAITING (Android RIL_CallState) | high (identity), medium (names) |
| +0x01 | u32 | call index (CP index) | stock re-maps to an Android index (`CallId`), and HANGUP converts back with `CallId::GetCpIndex` | high |
| +0x05 | u32 | TOA | 0x91 kept, anything else reported as 0x81 | high |
| +0x09 | u8 | isMpty (==1) | | high |
| +0x0a | u8 | isMT (==1) | | high |
| +0x0b | u8 | ALS | | high (copied), medium (meaning) |
| +0x0c | u8 | SIT call type | isVoice = type ∈ {0,1,4,5,10,12}; 3 = video; in v1.6 any other type makes the record be rejected | high |
| +0x0d | u8 | isVoicePrivacy (≠0) | | high |
| +0x0e | u8 | number length (≤82) | | high |
| +0x0f | 82 | number, ASCII | ends at +0x61 | high |
| +0x61 | u32 | number presentation | table 1 identity: 0 allowed, 1 restricted, 2 unknown, 3 payphone; for anything but 0/2 the number is blanked | high |
| +0x65 | u8 | name length (≤82) | | high |
| +0x66 | 82 | name, encoded per the DCS at +0xbc (decoded with `DecodingUssd`) | | high |
| +0xb8 | u32 | name presentation | as for the number | high |
| +0xbc | u8 | name DCS | | high |
| +0xbd | u32 | UUS type (table 2) | | high |
| +0xc1 | u32 | UUS DCS (table 3) | | high |
| +0xc5 | u8 | UUS length (≤128) | | high |
| +0xc6 | 128 | UUS data | ends at +0x146 | high |
| +0x146 | u8 | not read (pad) | end of v1.1 (327) | high (unread) |
| +0x147 | u32 | audio quality (v1.2+) | if 0, stock fills it from its AudioService WB-AMR state | high |
| +0x14b | u8 | forwarded number length (v1.6, ≤32) | | high |
| +0x14c | 32 | forwarded number | end of v1.6 (364) | high |

---

## 3. Call control

| ID | Name | Request (len) | Response | Stock caller | Conf. |
|---|---|---|---|---|---|
| 0x0004 | ANSWER | bare (12) | header only | `BuildAnswer` stream 0x71590; `AnswerHandler::OnRequest` ril 0x17b790, 5 s | high |
| 0x0008 | HANGUP | **20**: 0x0c u32 CP call index, 0x10 u32 mode | header only | `BuildHangup(int)` stream 0x71650 writes mode **1**; `BuildHangupMulti(int)` 0x716c0, same ID, mode **2**. `HangupHandler::OnRequest` ril 0x17be30 uses mode 1 when the call list holds exactly one call, mode 2 otherwise | high (layout), low (meaning of mode) |
| 0x0500 | HANGUP_WAITING_OR_BACKGROUND | bare (12) | header only | `BuildHangupWaitingOrBackground` stream 0x71b90, 5 s | high |
| 0x0501 | HANGUP_FOREGROUND_RESUME_BACKGROUND | bare (12) | header only | stream 0x71bf0, **60 s** timeout | high |
| 0x0002 | GET_LAST_CALL_FAIL_CAUSE | bare (12) | 0x0c u32 cause, passed to Android as is (3GPP 24.008 cause numbers / Android LastCallFailCause: 1, 16, 17, 31, 34, 68, 240-243 are recognised; others logged and passed on; no payload → 0xffff ERROR_UNSPECIFIED) | `BuildLastCallFailCause` stream 0x71730; adapter stream 0x417e0; handler ril 0x17c460/0x17c610 | high (offset), medium (values) |
| 0x000e | CALL_CONFIRM_FEATURE_SET_REQ | 13: 0x0c u8 | 0x0c u8 result | `BuildSetCallConfirm(int)` stream 0x72a50. **Never called by libsitril** | high |
| 0x000f | CALL_CONFIRM | bare (12) | 0x0c u8 result | `BuildSendCallConfirm` stream 0x72b20; only from `SetCallConfirmHandler::OnRequest` ril 0x17e480 (RIL_REQUEST_SEND_CALL_CONFIRM, internal msg 0x42c) | high |

---

## 4. DTMF

| ID | Name | Request | Stock | Conf. |
|---|---|---|---|---|
| 0x0003 | DTMF (burst) | **77**: 0x0c u8 length (≤64), 0x0d 64 bytes ASCII digits | `ProtocolDtmfBuilder::BuildDtmf` (same code as stream 0x71810); `DtmfHandler` ril 0x198330, 15 s | high |
| 0x0005 | DTMF_START | **15**: 0x0c u8 = bool arg, 0x0d u8 = **1**, 0x0e u8 = digit (ASCII) | `DtmfStartHandler::OnRequest` ril 0x198660 passes bool **0** and the digit; sends only when its service state checks pass (field 0x1b0 == 4 and 0x31c == 1, likely "radio on" and "in call"), 15 s | high (layout), low (meaning of 0x0c/0x0d) |
| 0x0006 | DTMF_STOP | bare (12) | `DtmfStopHandler` ril 0x198a90, 15 s | high |

---

## 5. Call indications and what the RIL does with them

Handlers are created by `CscHandlerFactory::OnLoad` ril 0x17f560 (internal IDs:
0x3ff call state, 0x400 ring, 0x42e call present, 0x422 ringback tone).

| ID | Name | Payload read by stock | Action | Conf. |
|---|---|---|---|---|
| 0x0009 | IND_CALL_STATE_CHANGED | **none** (handler never touches the payload) | `CallStateChangedHandler::OnIndication` ril 0x17cb30: RIL_UNSOL_RESPONSE_CALL_STATE_CHANGED (1001), no data → Android polls 0x0000 | high (stock ignores it); whether the modem sends a payload: not visible |
| 0x000a | IND_CALL_RING | none | `CallRingingHandler` ril 0x17cd10: RIL_UNSOL_CALL_RING (1018) then 1001 | high |
| 0x0010 | IND_CALL_PRESENT_IND | none | `UnsolCallPresentHandler` ril 0x17e7d0: bare OEM unsol **6003** (UNSOL_CALL_PRESENT_IND). libril_sitril knows 6003 only in `requestToString`; no handler for it found there | high (libsitril), medium (front end) |
| 0x0a02 | IND_RINGBACK_TONE | 0x08 u32 state (≠0 = play local ringback); 0x0c u8 flag if len ≥ 16 | RIL_UNSOL_RINGBACK_TONE | high |
| 0x0a0c | IND_WB_AMR_REPORT | 0x08 u8 status; 0x09 u8 call type if len ≥ 10 | `AudioService::OnWBAMRReportNtf` ril 0x134f00: OEM unsol 6004, 1001, updates the codec info pushed to the audio HAL | high (offsets), medium (meaning) |

**Incoming-call confirmation:** `BuildSetCallConfirm` (0x000e) is never called,
and 0x000f is sent only on an explicit RIL request that nothing in the stock HAL
front end issues on its own. Inference: on stock the call-confirm feature stays
off, so the modem confirms MT setup itself, and a client gets 0x0009/0x000a
and answers with 0x0004. If IND 0x0010 ever arrives, send 0x000f (low).

---

## 6. Network selection and CS registration

### 0x070a SET_PREFERRED_NTW_TYPE / 0x070b GET

`BuildSetPreferredNetworkType(int)` stream 0x772e0: len **16**, 0x0c u32 = table
stream 0x2b354 [RIL value], RIL value > 53 → 10. GET: bare request; response
0x0c u32, mapped back by `ProtocolNetPrefNetTypeAdapter::GetPreferredNetworkType`
stream 0x4c000 (pair table stream 0x2a874). High.

| Android type | meaning | SIT value |
|---|---|---|
| 0 | GSM/WCDMA, WCDMA preferred | 0 |
| 1 | GSM only | **1** |
| 2 | WCDMA only | **2** |
| 3 | GSM/WCDMA auto (PRL) | **3** |
| 9 | LTE/GSM/WCDMA | 9 |
| 11 | LTE only | 11 |
| 12 | LTE/WCDMA | 12 |
| 0-12 | (all) | identity |
| 13..22 | TD-SCDMA mixes | 23..32 |
| 23 NR only, 24 NR/LTE | | 13, 14 |
| 25..28 | | set table: 17,16,17,18; reverse table: 15,16,17,18 (the set table's 25→17 looks like a vendor bug) |
| 29..31 | | 33..35 |
| 32 | | set 16, reverse 36 |
| 33 NR/LTE/GSM/WCDMA | | 37 |
| 34..49 | | 10 (fallback) |
| 50..53 | | 50..53 |

Sent by `NetworkService::DoSetPreferredNetworkType` ril 0x156e10 (internal msg
4030), which takes an Android RAF bitmap and converts it with
`RadioConvUtils::getNetworkTypeFromRaf`; 30 s timeout. Medium: which Android
request lands there (legacy setPreferredNetworkType[Bitmap]).

### 0x074f SET_ALLOW_NETWORK / 0x0750 GET_ALLOW_NETWORK

`BuildSetAllowedNetworkTypeBitmap(int)` stream 0x78b30: len **16**, 0x0c u32 =
SIT RAT bitmap converted from Android's RAF bitmap. GET: bare; response 0x0c u32,
converted back by `ProtocolNetGetAllowNetworkAdapter::GetRat` stream 0x4f620. High.

| SIT bit | RAT (Android RAF bit) |
|---|---|
| 0 | unknown (0) |
| 1 | GPRS (1) |
| 2 | EDGE (2) |
| 3 | UMTS (3) |
| 4, 5, 6 | HSDPA, HSUPA, HSPA (9, 10, 11) |
| 7 | LTE (14) or LTE_CA (19) |
| 8 | HSPAP (15) |
| 9 | GSM (16) |
| 10 | TD-SCDMA (17) |
| 11-15 | IS95A, IS95B, 1xRTT, EVDO_0, EVDO_A (4-8) |
| 16, 17 | EVDO_B, eHRPD (12, 13) |
| 18 | NR (20) |

Useful values: GSM-only (GSM|GPRS|EDGE) **0x00000206**; WCDMA-only
(UMTS|HSDPA|HSUPA|HSPA|HSPAP) **0x00000178**; GSM+WCDMA **0x0000037e**;
+LTE **0x000003fe**; +NR **0x000403fe**.

**Which one `setAllowedNetworkTypesBitmap` sends:** libril_sitril
`RadioImpl_1_6::setAllowedNetworkTypesBitmap` (0xf1700) dispatches RIL request
**222** (RIL_REQUEST_SET_ALLOWED_NETWORK_TYPES_BITMAP); in libsitril the matching
`SetAllowedNetworkTypeBitmapHandler::OnRequest` ril 0x1a2bb0 sends **0x074f**
(30 s) and then emits OEM unsol 20118 carrying the bitmap. High for the handler,
medium for the 222→handler link (by name; the request→internal-ID table was not decoded).

### 0x0700 GET_CS_REG_STATE response (re-checked for this build)

`ProtocolNetVoiceRegStateAdapter` stream 0x4aaf0-0x4b110. **The S5300 layout still
holds** for 0x0c reg state, 0x0d reject cause, 0x0e RAT, 0x0f u16 LAC, 0x13 u32
cell ID, 0x17 u8 PSC, 0x20 u32 ECI (high). Two changes:
- reg state is passed through for 1, 2, 3, 4, 5, 10, 12, 13, 14, 20, 50; every
  other value (0 included) reads as 0 (high);
- TAC/PCI/channel/NR CID take a "v2" path when the payload is ≥ 0x4c bytes
  (TAC at 0x44 for one sub-variant, otherwise 0x0c of an inner block; v1 TAC stays at 0x18).
  Not needed for CS calls; low.

---

## 7. Audio (0x0axx)

Builders (`ProtocolSoundBuilder`, stream 0x83620-0x83b50), all high:

| ID | Name | Request |
|---|---|---|
| 0x0a00 | SET_MUTE | 16: 0x0c u32 (arg ≠ 0 → 1) |
| 0x0a01 | GET_MUTE | bare |
| 0x0a03 | SET_VOLUME | 16: 0x0c u32 |
| 0x0a05 | SET_AUDIOPATH | 16: 0x0c u32 path, passed through unchanged from the client |
| 0x0a06 | GET_AUDIOPATH | bare; response 0x0c u32 |
| 0x0a07 | SET_MULTI_MIC | 16: 0x0c u32 |
| 0x0a09 | SWITCH_VOICE_CALL_AUDIO | 13: 0x0c u8 |
| 0x0a0a | SET_AUDIO_CLK | 13: 0x0c u8 |
| 0x0a0b | SET_AUDIO_LOOPBACK | 20: 0x0c u32 (arg ≠ 0), 0x10 u32 (path, remapped 0x41-0x4c / 0x81-…) |
| 0x0a0d | SET_WB_CAPABILITY | 16: 0x0c u32 (0..3, else not built) |
| 0x0a0e | GET_WB_CAPABILITY | bare |

**Who sends them: only on request, never on call state (high).** The only
callers are request handlers: `SetAudioPathHandler` ril 0x1769b0,
`SetAudioClockHandler` 0x177730, `SwitchVoiceCallAudioHandler` 0x178530,
`SetMuteHandler` 0x177de0, `SetVolumeHandler`, `SetMultiMicHandler`,
`SetAudioLoopbackHandler`, and `AudioService::DoSetWbAmrCapability` 0x135110 (OEM
request 7019-7022 range). No call-state, ring or call-list code path builds a
0x0axx message. Their clients are `libsitril-audio.so` (`RilAudioOpen`,
`SetAudioPath`, `SetAudioClock`, `SetMute`, `SetAudioVolume`, `SetMultiMic`,
`SetAudioLoopback`, `SetTtyMode` C exports, sending RIL-client commands 14, 18,
10, 12, 16 …): an API **for the audio HAL**. In the other direction,
`libgooglerilaudio.so` (`RilAudioClientImpl::updateCsCallInfo`,
`updateVoiceRat`, `updateAudioInfo`) pushes CS call lists, the voice RAT and
the WB-AMR codec state from the RIL to the audio HAL's
`IAudioExtension` AIDL. So on stock, the audio HAL hears "CS call active, codec
X" from the RIL and then (presumably) drives SET_AUDIOPATH/SET_AUDIO_CLK itself
through libsitril-audio. Which values it sends is in the audio HAL, not in these
files (open question 1).

---

## 8. USSD

**0x0505 SEND_USSD**, len **197**, two builders (stream 0x72320, 0x72870):

| Off | Size | Field | Conf. |
|---|---|---|---|
| 0x0c | u8 | `!flag`: **0 = new MO USSD request**, **1 = reply within a session** after the network sent IND 0x0510 with status 1 (further action required). SupplementaryService keeps the flag (`+0x338`): 1 initially and after each send, set to `status != 1` on each IND | high (code), medium (meaning) |
| 0x0d | u8 | DCS: **0x0f** (GSM 7-bit, language unspecified) for `BuildSendUssd`; caller's DCS for `BuildSendEncodedUssd` | high |
| 0x0e | u8 | data length in bytes (≤182) | high |
| 0x0f | 182 | data: `BuildSendUssd` converts ASCII → GSM-7 default alphabet (`convertAsciiToGsm7bitBasicCharSet`) and **packs** it 7-bit (`packing_gsm7bit`); `BuildSendEncodedUssd` hex-decodes a caller string | high |

0x0506 CANCEL_USSD: bare (`BuildCancelUssd`), 60 s. Callers:
`SupplementaryService::DoSendUssd` ril 0x173330 (60 s timeout),
`DoSendEncodedUssd` 0x1740f0, `DoCancelUssd` 0x173090.

**0x0510 IND_ON_USSD** (`ProtocolUssdIndAdapter` stream 0x41e30/0x42080;
`SupplementaryService::OnUssd` ril 0x173660):

| Off | Size | Field | Conf. |
|---|---|---|---|
| 0x08 | u8 | status, table 10 identity 1..5 → Android USSD mode (1 = further user action / REQUEST; 0 NOTIFY, 2 NW release, 3 local client, 4 not supported, 5 NW timeout as Android numbers them) | high (offset), medium (values) |
| 0x09 | u8 | DCS (3GPP 23.038 CBS DCS) | high |
| 0x0a | u8 | length (≤182, else ignored) | high |
| 0x0b | len | data, decoded by `DecodingUssd(dcs, …)` (GSM-7 packed / UCS2 / 8-bit) | high |

Stock forwards it as RIL_UNSOL_ON_USSD (1006).

---

## 9. Gates in the dial/answer path

What the code shows (high):
- `DialHandler::OnRequest` and `AnswerHandler::OnRequest` check nothing but a
  non-null request; no IMS registration, voice-domain, VoPS, voice-operation or
  call-capability state is consulted. `GetCurrentCallListHandler::OnRequest`
  answers locally only when the radio is unavailable or an emergency call is
  waiting.
- `CscService::OnVoiceRegistrationStateChanged` / `OnImsRegistrationStateChanged`
  are empty for call purposes (no SIT sends).
- **0x091a SET_VOICE_OPERATION** (`BuildSetVoiceOperation` stream 0x74a60): len
  16, 0x0c u32 = **0 if arg == 0, else 3**. **0x091b GET**: bare; response 0x0c
  u32 (≠0 → true). Sent only by `MiscService::DoSetVoiceOperation` ril 0x1463b0 for an OEM request (response
  ID 5098): never at start-up, never from the call path.
- **0x092f SET_PREFERRED_CALL_CAPABILITY** (stream 0x74b30): len 16, 0x0c u32 passed through.
  **0x0930 GET**: response 0x0c u32. Only from `MiscService::DoSetPreferredCallCapability`
  ril 0x146810 (OEM request, response ID 5059).
- Emergency only: `EmergencyCallHelper::NeedToWaitRegi` can hold an emergency dial until registration.

Inferred (low): whether the CP itself refuses a CS DIAL while IMS-registered on
LTE (VoLTE-preferred domain), or after a voice-operation mode of 3, can't be
seen here. With the RAT forced to GSM/WCDMA (0x070a value 0 or 3, or 0x074f
0x37e) the call is CS without CSFB. On LTE the modem must do CSFB, which needs
a combined EPS/IMSI attach; the modem's NV decides that, the RIL doesn't.

---

## Open questions

1. **Audio values:** which SET_AUDIOPATH / SET_AUDIO_CLK / SWITCH_VOICE_CALL_AUDIO
   values (and in which order around call setup) the stock audio HAL sends
   through `libsitril-audio`, and whether the Tensor audio HAL uses them at all
   or routes CP voice through the AoC by itself. This needs the audio HAL from `vendor.img`
   (grep for `RilAudioOpen`/`SetAudioPath` users) or a stock `logcat -b radio` capture.
2. Does the modem send a payload with 0x0009 / 0x000a / 0x0010? Stock ignores
   it; only a capture can tell.
3. HANGUP 0x10 "mode" (1 vs 2): the builders' names say single vs multi-call release;
   the semantics of 2 (release all on that index's group?) are unconfirmed.
4. The exact RIL request → internal-ID table (to prove that 222 →
   SetAllowedNetworkTypeBitmapHandler and that legacy preferred-type requests → 0x070a) was not decoded.
5. SET_VOICE_OPERATION 0 vs 3: what the modes mean (CS-only vs IMS-preferred?)
   and whether Google's vendor services send it at boot (it comes from outside libsitril).
6. DTMF_START 0x0c (stock 0) and 0x0d (always 1): meaning unknown.
7. GET_CS_REG_STATE v2 (≥ 0x4c) layout of TAC/PCI/NR fields.
8. Whether the CP requires anything before accepting CS DIAL on this firmware
   (none in the RIL); the first hardware test should DIAL on a GSM/WCDMA-only
   RAT with IMS stopped, and log every indication.
