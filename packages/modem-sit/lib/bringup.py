# SPDX-License-Identifier: MIT
"""The start-up sequence for a freshly booted CP, using the service's IPC0
owner. This order registered on LTE with IMS voice and SMS on this phone:

  1. wait for the USIM application to be READY (type 2, state 5); a PIN,
     PUK or network lock ends start-up at once (no PIN entry here);
  2. the carrier's settings: [network] apn, attach_apn, ims_apn, ims_first
     and internet_cid when typed, else the SIM's own (GET_IMSI's home
     network code looked up in the carrier overrides and database,
     carrier_apn.py; the overrides also carry a carrier's data profiles).
     Then read the radio state (AT+CFUN?) and, with the radio as found, send
     the initial attach APN (attach_apn, else apn; none: not sent, the
     modem attaches with its carrier profile, as stock's RIL did on a
     Verizon network; no APN known: not sent either), every data profile
     (profile 0 from apn unless [profiles], or the override, has its own,
     then the rest; none without an APN), NR mode 0 ([network] nr = off:
     stay on LTE; NR registered but carried no traffic on this phone) and,
     with [network] rat other than auto, the preferred network type
     (SET_PREFERRED_NTW_TYPE, read back);
  3. radio on (AT+CFUN=1) once, unless it was already on: stock's order,
     with no radio cycle (device/cheetah/MODEM-PROVIDER-PROFILES.md
     section 2). An unreadable radio state falls back to 0.3.14's cycle
     (AT+CFUN=0 first). Then wait for packet registration (on LTE with
     nr = off and rat = auto; on any RAT, or circuit-switched alone after
     CS_ONLY_GRACE s, with rat set) and log how long it took;
     With attach_apn = none, wait up to ATTACH_BEARER_WAIT s for the modem's
     own attach bearer (listed with its P-CSCF; every bearer listed then is
     recorded as modem-owned and never released);
  4. the internet bearer (internet_cid, 1 unless the carrier attaches on
     its IMS APN; its rmnet device is found by omamobile-sit-data), when an
     APN is known: without one the phone registers for calls and SMS and
     reports mobile data unavailable;
  5. IMS: stack start, then ADD_PDN_INFO for the modem's attach bearer when
     one with a P-CSCF is listed (no IMS setup of our own, as stock); else
     the IMS bearer (CID 2; IPv6, or the IMS profile's
     home IP type, as stock takes it from the IMS APN), the hidden menu and
     the OMA-DM menu, ADD_PDN_INFO (its P-CSCF from the bearer's PCO, else
     from the ISIM's EF_PCSCF with [network] ims_pcscf_from_isim = yes, a
     name resolved over the IMS bearer, the internet bearer's DNS or the
     host resolver), then wait for an IMS registration with voice and SMS.
     The stock IMS service and its requests: device/cheetah/IMS-SHANNON.md.

No retransmission of SMS/calls and no warm CP restart. A failed or uncertain
step up to the internet bearer ends start-up; the service exits and the
modem stays up for diagnosis. An IMS step that fails leaves the service
running with data only, unless [network] ims_required = yes.
"""
import struct
import time

from at import radio, radio_state
import carrier_apn
from data_call import APN_TYPES, activate, attach_bearer, configured_profiles, entries, initial_attach
from data_call import owned_ids, provision_profiles, record_modem_owned, summary
import data_call
from data_call import paths as bearer_paths
from ims import register, start_stack
from isim import bearer_dns, ipv6_pcscf, resolve_on_bearer, resolve_system
from cs import NETWORK_TYPES, RATS, cs_registration
from radio_settings import SAVED_NR, allowed_network_types, nr_mode, preferred_network_type
from sit import ModemError


def ims_ip_type(profiles, ims_apn):
    """The IMS bearer's PDP type: the home protocol of the [profiles] entry
    with the ims type for ims_apn, as stock takes it from the IMS APN
    (Verizon's IMS APN is IPv4v6 at home), else IPv6 (unchanged from 0.3.19)."""
    for profile in profiles:
        if profile.types & APN_TYPES['ims'] and profile.apn.lower() == ims_apn.lower():
            return profile.ip
    return 'ipv6'


def ims_apn_types(profiles, ims_apn):
    """The IMS setup's APN-type bitmask (request offset 0xf1): the whole
    bitmask of the [profiles] entry with the ims type for ims_apn, as stock's
    builder copies the APN's supported types (Verizon's IMS APN: ims|ia,
    0x140), else None (IMS alone, 0x40, unchanged from 0.3.22)."""
    for profile in profiles:
        if profile.types & APN_TYPES['ims'] and profile.apn.lower() == ims_apn.lower():
            return profile.types
    return None


def resolve_default_network(name):
    """AAAA as stock's IMS service resolves an ISIM P-CSCF name
    (InetAddress.getByName on the default network: the internet bearer
    without Wi-Fi): the internet bearer's own DNS servers from its setup
    response, then the host resolver, which may be another link."""
    found = []
    response = bearer_paths(data_call.INTERNET_CID)[1]
    if response.exists():
        bearer = response.read_bytes()
        if len(bearer) >= 132 and any(bearer[9:25]):
            source, servers = bearer_dns(bearer)
            try:
                found = resolve_on_bearer(name, source, servers) if servers else []
            except (OSError, ValueError):
                found = []
            if found:
                print(f'P-CSCF from ISIM: {name} resolved through the internet bearer\'s DNS', flush=True)
    return found or resolve_system(name)


def sim_ready(payload):
    if len(payload) < 3 or payload[2] > 8 or len(payload) < 3 + payload[2] * 63:
        raise ValueError('Unexpected SIM status layout')
    return any(
        payload[i:i + 2] == bytes([2, 5])
        for i in range(3, 3 + payload[2] * 63, 63))


# AOSP RIL_AppState values that need the user (the RIL has no PIN entry):
# PIN, PUK and subscription personalisation (a network lock).
LOCKS = {2: 'PIN', 3: 'PUK', 4: 'network'}
LOCK_ADVICE = {
    'PIN': 'the SIM PIN lock is on; the RIL has no PIN entry: turn the lock off in another phone',
    'PUK': 'the SIM is PUK-blocked: unblock it with the carrier\'s PUK in another phone; never guess PUKs',
    'network': 'the SIM is network-locked (subscription lock): ask the carrier, or use another SIM',
}
# A lock must hold this long before start-up gives up (a card that is still
# initialising may report a transient state).
LOCK_GRACE = 10


def sim_lock(payload):
    """The lock of the USIM application (else of the first one), or None.
    Reads only the application type and state bytes."""
    if len(payload) < 3 or payload[2] > 8 or len(payload) < 3 + payload[2] * 63:
        raise ValueError('Unexpected SIM status layout')
    if payload[0] != 1 or not payload[2]:
        return None
    apps = [payload[i:i + 2] for i in range(3, 3 + payload[2] * 63, 63)]
    app = next((a for a in apps if a[0] == 2), apps[0])
    return LOCKS.get(app[1])


def usim_aid(payload):
    """The READY USIM application's AID (kept in memory for GET_IMSI, never
    logged), or None."""
    if len(payload) < 3 or payload[2] > 8 or len(payload) < 3 + payload[2] * 63:
        return None
    for i in range(3, 3 + payload[2] * 63, 63):
        if payload[i:i + 2] == bytes([2, 5]) and 1 <= payload[i + 3] <= 16:
            return payload[i + 4:i + 4 + payload[i + 3]]
    return None


def read_imsi(client, aid):
    """GET_IMSI (MODEM-SIT-RESEARCH 3.2: u8 AID length, 16-byte AID; the
    answer is u8 length, then ASCII digits). The IMSI goes straight to the
    carrier lookup and is never logged, stored or published."""
    request = bytes([len(aid)]) + aid.ljust(16, b'\0')
    answer = client.request(0x0400, request, timeout=10)
    if not answer or not 6 <= answer[0] <= 15 or len(answer) < 1 + answer[0]:
        raise ValueError('Unexpected IMSI layout')
    digits = answer[1:1 + answer[0]].decode('ascii', 'replace')
    if not digits.isdigit():
        raise ValueError('Unexpected IMSI layout')
    return digits


def typed(net, key):
    """A value typed in [network], or '' for empty and "auto"."""
    value = net.get(key, '').strip()
    return '' if value.lower() == 'auto' else value


def yes_no(value, key):
    value = value.strip().lower()
    if value in ('yes', 'true', 'on', '1'):
        return True
    if value in ('no', 'false', 'off', '0'):
        return False
    raise ValueError(f'[network] {key} must be yes, no or auto')


def choose_apn(client, net, sim_payload):
    """The carrier settings for this start-up and where they came from.

    apn: the internet APN ('' when none is known: no internet bearer);
    attach_apn: the APN the modem registers with ('' means the internet
    APN, "none" means that no attach APN is sent); ims_apn; ims_first and
    internet_cid (the [network] keys' meaning); profiles: a carrier
    override's data profile lines, for data_call.configured_profiles.
    source and attach_source: 'manual' ([network] apn, attach_apn),
    'override' or 'carrier-database' (the SIM's home network code), 'none'
    (no internet APN) or 'same' (attach with the internet APN).

    A typed value always wins. The SIM is read for whatever isn't typed: a
    typed internet APN still takes the carrier's attach APN, bearer order
    and profiles. Logs sources only: never the IMSI, the network code or an
    APN (an APN can tell which carrier a phone uses)."""
    manual = {key: typed(net, key) for key in ('apn', 'attach_apn', 'ims_apn', 'ims_first', 'internet_cid')}
    found = None
    if not all(manual.values()):
        aid = usim_aid(sim_payload)
        try:
            if aid is None:
                raise ValueError('no USIM application')
            found = carrier_apn.lookup(read_imsi(client, aid))
        except (ModemError, TimeoutError, ValueError) as error:
            print("Startup: the SIM's home network could not be read (" + type(error).__name__ + ')', flush=True)
    found = found or {}
    labels = {'override': "the project's carrier overrides", 'carrier-database': 'the carrier database'}
    apn = manual['apn'] or found.get('apn', '')
    source = 'manual' if manual['apn'] else (found['source'] if apn else 'none')
    attach = manual['attach_apn'] or found.get('attach_apn', '')
    attach_source = 'manual' if manual['attach_apn'] else (found['source'] if attach else 'same')
    if manual['ims_first']:
        ims_first = yes_no(manual['ims_first'], 'ims_first')
    else:
        ims_first = found.get('ims_first') is True
    if manual['internet_cid']:
        if not manual['internet_cid'].isdigit():
            raise ValueError('[network] internet_cid must be 1..15 and not 2 (IMS), or auto')
        internet_cid = int(manual['internet_cid'])
    else:
        internet_cid = found.get('internet_cid') or 1
    if source in labels:
        print(f'Startup: APN chosen from {labels[source]}', flush=True)
    if attach_source in labels:
        print(f'Startup: attach APN chosen from {labels[attach_source]}'
              + (' (none: not sent)' if attach.lower() == 'none' else ''), flush=True)
    if found.get('refused'):
        print("Startup: the project's carrier override for this SIM has values that don't check, "
              'left out: ' + ', '.join(found['refused']), flush=True)
    if found.get('source') == 'override' and (found.get('profiles') or found.get('ims_first') is not None
                                              or found.get('internet_cid')):
        print(f"Startup: bearer order and data profiles from {labels['override']}"
              + (' (typed values kept)' if any(manual.values()) else ''), flush=True)
    if not apn:
        print('Startup: no APN for this SIM in the carrier database; registering for calls and SMS '
              'without mobile data (set [network] apn in /etc/omamobile/modem-sit.conf)', flush=True)
    return dict(apn=apn, attach_apn=attach, ims_apn=manual['ims_apn'] or found.get('ims_apn') or 'ims',
                ims_first=ims_first, internet_cid=internet_cid, profiles=list(found.get('profiles') or []),
                source=source, attach_source=attach_source)


def data_snapshot(client, label):
    """Registration and the data-call list, as the modem reports them at
    registration: whether a bearer is ever listed before the setup. States,
    codes and counts only."""
    try:
        reg = client.request(0x0701)
        calls = client.request(0x0602)
    except (TimeoutError, RuntimeError) as error:
        print(f'{label}: snapshot unavailable: {error}', flush=True)
        return
    state = (reg[0], reg[1], reg[3]) if len(reg) >= 4 else tuple(reg[:4])
    print(f'{label}: PS state, reject, RAT {state}; data calls listed {calls[0] if calls else "none"}',
          flush=True)


# With attach_apn = none, how long after packet registration start-up waits
# for the modem's own attach bearer to be listed with a P-CSCF. On stock
# (Verizon network, 2026-11-02) it arrived unsolicited with the attach.
ATTACH_BEARER_WAIT = 20


def find_attach_bearer(service, deadline, stopped, *, adopt_unknown):
    """The data-call item of an IMS-capable bearer the modem brought up on
    its own (data_call.attach_bearer: active, IPv6 or IPv4v6, with a P-CSCF,
    not one sitd owns), from GET_DATA_CALL_LIST and the latest
    IND_DATA_CALL_LIST_CHANGED, polled until deadline (monotonic); or None.
    Each list is logged when it changes, as CID, type, active, P-CSCF and
    DNS counts: never an address. The bearer found is recorded as
    modem-owned. adopt_unknown: also record every other listed bearer sitd
    doesn't own (only before sitd has set up any of its own)."""
    client = service.client
    logged = {}
    found = None

    def check():
        nonlocal found
        for source, payload in (('list', client.request(0x0602)),
                                ('indication', service.data_call_list)):
            if payload is None:
                continue
            try:
                items = entries(payload)
            except RuntimeError as error:
                line = f'not decoded ({error}, {len(payload)} bytes)'
                items = []
            else:
                line = f'{len(items)} item(s)' + ''.join(f'; {summary(i)}' for i in items)
            if logged.get(source) != line:
                print(f'data-call {source}: {line}', flush=True)
                logged[source] = line
            owned = owned_ids()
            if adopt_unknown:
                unknown = {i[2] for i in items} - owned
                if unknown:
                    record_modem_owned(unknown)
            found = attach_bearer(items, owned)
            if found is not None:
                return True
        return False

    try:
        if not check() and deadline > time.monotonic():
            wait_for(service, check, deadline - time.monotonic(), stopped)
    except TimeoutError:
        pass
    if found is None:
        print('no modem-owned attach bearer with a P-CSCF listed', flush=True)
        return None
    record_modem_owned({found[2]})
    print(f'modem-owned attach bearer for IMS: {summary(found)}', flush=True)
    return found


def packet_registered(payload, *, lte=False):
    return len(payload) >= 4 and payload[0] in (1, 5) and (not lte or payload[3] == 14)


# With [network] rat set, how long start-up waits for packet registration
# once the modem is registered for circuit-switched service alone.
CS_ONLY_GRACE = 20


def rat_setting(net):
    """[network] rat: auto (the default: the modem's own network type, never
    sent) or a key of cs.NETWORK_TYPES. A mistyped value keeps auto rather
    than stopping start-up."""
    rat = net.get('rat', 'auto').strip().lower() or 'auto'
    if rat not in RATS:
        print(f"rat = {rat!r} isn't one of {', '.join(RATS)}; the modem's own network type is kept",
              flush=True)
        return 'auto'
    return rat


def wait_for(service, predicate, seconds, stopped):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if stopped():
            raise InterruptedError('Modem startup stopped')
        service.pump()
        try:
            ready = predicate()
        except TimeoutError:
            # CP may briefly stop answering status requests while its SIM
            # application initializes. Only these read-only polls retry.
            ready = False
        if ready:
            service.pump()
            return
        # Receive and durably handle SMS throughout startup. Calls never
        # auto-answer; the same Service retains them for the user.
        until = time.monotonic() + 1
        while time.monotonic() < until:
            if stopped():
                raise InterruptedError('Modem startup stopped')
            packet = service.client.next_indication(.1)
            if packet:
                service.event(packet)
    raise TimeoutError('Modem registration deadline exceeded')


def start(service, settings, stopped=lambda: False):
    client = service.client
    net = settings['network']
    ip_type = net.get('ip_type', 'ipv4v6')
    # A bad [profiles] line stops here, before the SIM and the radio; the
    # set is built again below with the APN chosen for this SIM.
    try:
        configured_profiles(settings, '')
    except ValueError as error:
        raise RuntimeError(f'Bad data profile in /etc/omamobile/modem-sit.conf: {error}') from None
    # [network] rat other than auto: the network type is sent before radio
    # on, and registration on GSM or UMTS, or for circuit-switched service
    # alone, counts (LTE is no longer required).
    network_type = NETWORK_TYPES.get(rat_setting(net))
    previous = None
    locked = None
    last = b''
    sim_already_ready = False

    def usim_ready():
        nonlocal previous, locked, last, sim_already_ready
        payload = client.request(0x0200)
        ready = sim_ready(payload)
        last = payload
        if previous is None and ready:
            sim_already_ready = True
        # Card state and application type/state only: never AIDs or labels.
        state = (payload[0], tuple((payload[i], payload[i + 1])
                 for i in range(3, 3 + payload[2] * 63, 63)))
        if state != previous:
            print('SIM card state and application type/state:', state, flush=True)
            previous = state
        lock = None if ready else sim_lock(payload)
        if lock is None:
            locked = None
        elif locked is None or locked[0] != lock:
            locked = (lock, time.monotonic())
        elif time.monotonic() - locked[1] >= LOCK_GRACE:
            # Nothing is ever sent to unlock it: no PIN or PUK request is on
            # the allow-list, so a wrong guess can't use up a retry.
            raise RuntimeError('SIM not usable: ' + LOCK_ADVICE[lock])
        return ready
    service.stage('sim')
    print('Startup: waiting for physical USIM ready', flush=True)
    timeout = net.getint('sim_timeout', 120)
    try:
        wait_for(service, usim_ready, timeout, stopped)
    except TimeoutError:
        card = {None: 'no answer', 0: 'no SIM card detected', 1: 'card present, USIM not ready',
                2: 'card error'}.get(previous[0] if previous else None, 'unknown card state')
        raise TimeoutError(f'No ready USIM within {timeout} s ({card})') from None
    chosen = choose_apn(client, net, last)
    apn, ims_apn = chosen['apn'], chosen['ims_apn']
    # The APN the modem registers with: the carrier's attach APN when it has
    # one, else the internet APN; "none" sends no SET_INITIAL_ATTACH_APN at
    # all, as stock's RIL on a Verizon network (2026-11-02): the modem
    # attaches with its carrier profile's settings, and its attach bearer
    # (with the P-CSCF) carries IMS. Without any APN, the modem keeps its own.
    attach_apn = chosen['attach_apn'] or apn
    attach_none = attach_apn.lower() == 'none'
    cid = chosen['internet_cid']
    if not 1 <= cid <= 15 or cid == data_call.IMS_CID:
        raise ValueError('[network] internet_cid must be 1..15 and not 2 (IMS)')
    data_call.INTERNET_CID = cid
    try:
        profiles = configured_profiles(settings, apn, chosen['profiles'])
    except ValueError as error:
        raise RuntimeError(f'Bad data profile (/etc/omamobile/modem-sit.conf [profiles], or the carrier '
                           f'overrides): {error}') from None
    service.apn = dict(value=apn, source=chosen['source'], attach=attach_apn,
                       attach_source=chosen['attach_source'] if chosen['attach_apn'] else 'same')
    began = time.monotonic()
    service.stage('attach')
    level = radio_state()
    if level is None:
        # Unknown: 0.3.14's known-good cycle rather than a guess.
        print('Startup: radio state unreadable; switching it off before the attach settings', flush=True)
        radio(False)
        already_on = False
    else:
        already_on = level == 1
        print(f'Startup: radio state {level} ({"on: no radio cycle" if already_on else "off"})', flush=True)
    # Attaching on the IMS APN: ask for the P-CSCF in the attach, as stock does
    # for an IMS APN, since that bearer is the one IMS then uses.
    if attach_none:
        print('initial attach APN not sent (attach_apn = none): the modem attaches '
              'with its carrier profile', flush=True)
    elif attach_apn:
        ims_attach = (attach_apn != apn and net.getboolean('ims', True)
                      and attach_apn.lower() == ims_apn.lower())
        if attach_apn != apn:
            print('initial attach on attach_apn, not the internet APN'
                  + (' (the IMS APN: P-CSCF requested)' if ims_attach else ''), flush=True)
        initial_attach(client, attach_apn, ip_type, ims=ims_attach)
    if profiles and profiles[0].ident == 0 and profiles[0].apn != apn:
        print('data profile 0 from the profile lines, with another APN than the internet APN '
              '(the internet bearer uses the internet APN)', flush=True)
    if profiles:
        provision_profiles(client, profiles)
    # Voice settings the AP owns on stock (re/sit-cs-layouts.md, "0x091a"): read and logged at every
    # start; changed only when [network] voice_operation / call_capability name a value. On the
    # Pixel 10a with MegaFon (2026-12-21) the modem attached to LTE for data only (CS not registered)
    # whatever RATs were allowed, while stock Android showed CS registered on LTE.
    # Only with [network] voice = cs, so an IMS-mode start sends exactly what it always did.
    for name, get, put, key in () if net.get('voice', 'ims').strip().lower() != 'cs' else (
                               ('voice operation', 0x091b, 0x091a, 'voice_operation'),
                                ('preferred call capability', 0x0930, 0x092f, 'call_capability'),
                                ('device service (usage setting)', 0x0957, None, None)):
        try:
            current = struct.unpack_from('<I', client.request(get))[0]
            print(f'{name}: {current}', flush=True)
            wanted = net.get(key, '').strip() if key else ''
            if wanted and int(wanted) != current:
                client.request(put, struct.pack('<I', int(wanted)), timeout=30)
                after = struct.unpack_from('<I', client.request(get))[0]
                print(f'{name}: set to {wanted}, reads back {after}', flush=True)
        except Exception as error:
            print(f'{name}: not read or set ({error})', flush=True)
    type_after_radio = False
    if network_type is not None:
        # Before radio on, where stock sets its network type, so the modem
        # registers once on the chosen RATs. Refused with the radio off (as
        # SET_NR_MODE is on this modem), it is set right after radio on.
        try:
            preferred_network_type(client, network_type)
            try:
                allowed_network_types(client, network_type)
            except Exception as error:  # the type above is set; report and go on
                print('allowed network bitmap not set:', error, flush=True)
        except ModemError as error:
            if already_on:
                raise
            type_after_radio = True
            print(f'Preferred network type refused with the radio off ({error}); setting it after radio on',
                  flush=True)
    lte = net.get('nr', 'off') == 'off' and network_type is None
    nr_after_radio = False
    try:
        after_on = net.getboolean('nr_after_radio_on', False)
    except ValueError:
        # A mistyped value keeps today's order rather than stopping the
        # start after the attach settings were sent.
        print(f"nr_after_radio_on = {net.get('nr_after_radio_on')!r} isn't yes or no; "
              'the NR mode is set as by default', flush=True)
        after_on = False
    if net.get('nr', 'off') == 'off' and not already_on and after_on:
        # [network] nr_after_radio_on = yes: never with the radio off. On a
        # second Pixel 7 Pro this modem sometimes accepted SET_NR_MODE with
        # the radio off (reading 0) instead of refusing it, put the mode back
        # to 1 itself at radio on, and never reported packet registration
        # (state 20) until the deadline: a race with sitd's start-up speed,
        # in every boot there once energy-aware scheduling ran sitd on the
        # little cores. Set right after radio on, it held. Off by default:
        # the reference 7 Pro registers with the order below.
        nr_after_radio = True
        print('NR mode: set right after radio on (nr_after_radio_on)', flush=True)
    elif net.get('nr', 'off') == 'off':
        # Before radio on, as stock sets its network type: changed after
        # registration it made the CP register again. This modem refuses
        # SET_NR_MODE with the radio off (error 2, 2026-11-02), so then it is
        # set right after radio on, still before registration.
        try:
            nr_mode(client)
        except ModemError as error:
            if already_on:
                raise
            SAVED_NR.unlink(missing_ok=True)
            nr_after_radio = True
            print(f'NR mode refused with the radio off ({error}); setting it after radio on', flush=True)
    service.pump()
    carrier_manifest_set = bool(net.get('carrier_manifest', '').strip())
    if not already_on and carrier_manifest_set:
        # Stock applies the carrier profile before the radio comes on; with
        # the radio switched on first (2026-11-02) the modem confirmed the
        # profile 11 s later and then stopped searching. Wait for its status
        # here, so registration starts with the profile in place.
        limit = net.getint('carrier_manifest_timeout', 60)
        try:
            wait_for(service, lambda: service.carrier_status is not None, limit, stopped)
            print('Radio on after carrier config: status', service.carrier_status[0],
                  'cause', service.carrier_status[1], flush=True)
        except TimeoutError:
            if service.manifest_sent:
                print('Radio on without carrier config status after', limit, 's; manifest sent', flush=True)
            elif sim_already_ready:
                print('Radio on without carrier config status after', limit,
                      's; no request from the modem seen and the SIM was already ready when sitd '
                      "started (sitd likely started after CP ONLINE and missed the modem's "
                      'one-shot carrier-config window; if it does not register, reboot so sitd '
                      'starts with the modem)', flush=True)
            else:
                print('Radio on without carrier config status after', limit, 's; no request from the '
                      "modem seen (if sitd started after CP ONLINE, it may have missed the modem's "
                      'one-shot carrier-config window; reboot so sitd starts with the modem)',
                      flush=True)
    if not already_on:
        radio(True)
        # Stock switches the radio on with SIT SET_RADIO_POWER (0x0800: u32 2 = on, then two flag
        # bytes; MODEM-SIT-RESEARCH 3.1), not with AT+CFUN. On the Pixel 10a (2026-12-21) AT+CFUN=1
        # alone gave LTE packet registration but no circuit-switched registration, and SIT kept
        # reporting the radio as off; stock Android on the same phone and SIM is CS-registered on LTE.
        # With [network] voice = cs and radio_power = sit the SIT request is sent as well.
        if (net.get('voice', 'ims').strip().lower() == 'cs'
                and net.get('radio_power', 'at').strip().lower() == 'sit'):
            try:
                client.request(0x0800, struct.pack('<IBB', 2, 0, 0), timeout=30)
                print('SIT radio power on sent; state now',
                      struct.unpack_from('<I', client.request(0x0801, timeout=5))[0], flush=True)
            except Exception as error:
                print('SIT radio power on not accepted:', error, flush=True)
        began = time.monotonic()
        if nr_after_radio:
            nr_mode(client)
        if type_after_radio:
            preferred_network_type(client, network_type)
            try:
                allowed_network_types(client, network_type)
            except Exception as error:  # the type above is set; report and go on
                print('allowed network bitmap not set:', error, flush=True)
    service.stage('registering')
    if network_type is None:
        print('Startup: waiting for packet registration' + (' on LTE' if lte else ''), flush=True)
    else:
        print('Startup: waiting for packet or circuit-switched registration on any RAT', flush=True)
    timeout = net.getint('register_timeout', 180)
    first = None
    cs_only = False
    cs_since = None

    def registered():
        nonlocal first, cs_only, cs_since
        state = client.request(0x0701)
        since = ('start-up began (the radio was already on)' if already_on else 'radio on')
        if first is None and packet_registered(state):
            first = time.monotonic()
            print(f'Registration: packet registered {first - began:.1f} s after {since}, RAT {state[3]}',
                  flush=True)
        if network_type is None or packet_registered(state):
            return packet_registered(state, lte=lte)
        # GSM networks can serve calls and SMS before (or without) packet
        # service: GET_CS_REG_STATE registered home or roaming counts too.
        # Packet service usually follows within seconds; CS_ONLY_GRACE waits
        # for it so a phone that would get data isn't started without it.
        name, _, reject, rat = cs_registration(client.request(0x0700))
        if name not in ('home', 'roaming'):
            cs_since = None
            return False
        if cs_since is None:
            cs_since = time.monotonic()
            print(f'Registration: circuit-switched ({name}) {cs_since - began:.1f} s after {since}, '
                  f'RAT {rat}, reject {reject}; waiting up to {CS_ONLY_GRACE} s for packet service', flush=True)
        cs_only = time.monotonic() - cs_since >= CS_ONLY_GRACE
        return cs_only
    try:
        wait_for(service, registered, timeout, stopped)
    except TimeoutError as error:
        if carrier_manifest_set and not service.manifest_sent:
            detail = (
                'no carrier-config request from the modem was seen and the SIM was already ready '
                "when sitd started; sitd likely started after CP ONLINE and missed the modem's "
                'one-shot carrier-config window — reboot so sitd starts with the modem'
                if sim_already_ready else
                'no carrier-config request from the modem was seen; if sitd started after '
                'CP ONLINE, reboot so sitd starts with the modem'
            )
            raise TimeoutError(f'{error} ({detail})') from None
        raise
    registered_at = time.monotonic()
    data_snapshot(client, 'at registration')
    if cs_only:
        # No packet service: no bearer can be set up, so neither the internet
        # nor IMS is tried (a failed bearer would end start-up); calls and SMS
        # go over circuit-switched service with [network] voice = cs.
        service.ims_state = 'off' if not net.getboolean('ims', True) else 'failed'
        print('Startup: registered for circuit-switched service only; no mobile data or IMS '
              'until sitd starts again with packet registration', flush=True)
        return
    attach = None
    if attach_none:
        # Before sitd sets up anything: every bearer listed now is the
        # modem's own and is recorded so (never released). With IMS on, wait
        # for the attach bearer with its P-CSCF.
        wait = ATTACH_BEARER_WAIT if net.getboolean('ims', True) else 0
        attach = find_attach_bearer(service, registered_at + wait, stopped, adopt_unknown=True)
    ims_first = net.getboolean('ims', True) and chosen['ims_first']
    if not ims_first and apn:
        service.stage('data')
        service.internet_setup = dict(apn=apn, ip_type=ip_type)
        activate(client, apn, ip_type=ip_type, on_event=service.event)
        service.pump()
    if not net.getboolean('ims', True):
        service.ims_state = 'off'
        print('Startup: registered' + (' with data' if apn else ', no mobile data') +
              '; IMS off ([network] ims = no)', flush=True)
        return
    service.ims_state = 'pending'
    service.stage('ims')
    internet_up = not ims_first

    def internet():
        # With ims_first (stock's order: IMS bearer and ADD_PDN before any
        # other bearer), the internet comes up after the IMS setup, whether
        # that succeeded or not.
        nonlocal internet_up
        if internet_up or not apn:
            return
        service.stage('data')
        service.internet_setup = dict(apn=apn, ip_type=ip_type)
        activate(client, apn, ip_type=ip_type, on_event=service.event)
        service.pump()
        internet_up = True
    try:
        if carrier_manifest_set:
            # As stock's IMS service: no stack start while the modem applies
            # its carrier profile. The modem's 0x4602 arrives on its own after
            # the SIM loads; service.event answers it and records the 0x4601.
            limit = net.getint('carrier_manifest_timeout', 60)
            try:
                wait_for(service, lambda: service.carrier_status is not None, limit, stopped)
                print('IMS stack start released (after carrier config: status',
                      service.carrier_status[0], 'cause', service.carrier_status[1], ')', flush=True)
            except TimeoutError:
                detail = ('manifest sent' if service.manifest_sent else
                          'no request from the modem seen (if sitd started after CP ONLINE, reboot so '
                          'sitd starts with the modem)')
                print('IMS stack start released (timeout: no carrier config status in', limit, 's;',
                      detail, ')', flush=True)
        start_stack(client)
        if attach is None:
            # One more look (no wait): an attach bearer listed by now with
            # its P-CSCF is used as stock uses it; only that one is recorded.
            attach = find_attach_bearer(service, 0, stopped, adopt_unknown=False)
        fallback = None
        # With the modem's attach bearer, no IMS setup of our own: it carries
        # IMS. Otherwise sitd's own IMS bearer on CID 2, as before.
        if attach is None:
            ims_ip = ims_ip_type(profiles, ims_apn)
            print('IMS bearer PDP type', ims_ip, '(from the IMS profile)' if ims_ip != 'ipv6' else '', flush=True)
            activate(client, ims_apn, ims=True, ip_type=ims_ip,
                     apn_types=ims_apn_types(profiles, ims_apn), on_event=service.event)
        if attach is None and net.getboolean('ims_pcscf_from_isim', True):
            # The ISIM's EF_PCSCF when the PCO has none (one read-only file).
            def fallback(bearer):
                return ipv6_pcscf(client, client.request(0x0200), bearer,
                                  resolve_host=resolve_default_network)
        register(client, pcscf_required=net.getboolean('ims_pcscf_required', True),
                 pcscf_fallback=fallback, attach=attach)
        internet()
        print('Startup: waiting for IMS voice and SMS registration', flush=True)
        wait_for(service, lambda: service.registration().get('state') == 2 and
                 service.registration().get('features', 0) & 3 == 3,
                 net.getint('ims_timeout', 120), stopped)
    except (RuntimeError, TimeoutError, ValueError) as error:
        if not internet_up:
            # IMS failed before the internet: bring the internet up first,
            # so data is served whatever happens to IMS (its own failure
            # ends start-up as before).
            internet()
        # The internet bearer is up and owned: keep serving it. Nothing about
        # IMS is retried (an uncertain IMS bearer or ADD_PDN is never sent
        # twice); a registration the modem completes later still shows up
        # through its indication. ims_required = yes keeps the old rule.
        service.ims_state = 'failed'
        if net.getboolean('ims_required', False):
            raise
        print('Startup: IMS did not register (' + type(error).__name__ + ': ' + str(error) +
              ')' + ('; serving data only, no SMS or calls' if apn else '; no SMS, calls or mobile data'), flush=True)
        return
    service.ims_state = 'registered'
    print('Startup: LTE, IMS voice and SMS registered', flush=True)
