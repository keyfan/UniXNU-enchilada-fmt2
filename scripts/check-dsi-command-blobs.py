#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Guard: the DSI command blobs in the host test must be the blobs in the board device tree.

Why this guard exists
---------------------
`package/test_sdm845dsipanel.c` sends `qcom,mdss-dsi-on-command` and `qcom,mdss-dsi-off-command` to a
fake controller and checks the packed DMA buffers byte by byte. Those two arrays in the test were
copied out of `dts/enchilada.dts` by hand, and a hand copy drifts: someone retimes the panel in the
device tree, the kernel-side test keeps passing against the old bytes, and the first sign of trouble
is a panel that stays black on a device.

So the test is not allowed to be the only copy. This guard re-reads both properties out of the board
device tree, decodes them the way the module does (seven-byte header: type, last, virtual channel,
acknowledge, settle time, 16-bit length), and requires

  * the byte count the module's `SDM845_DSI_PANEL_ON_COMMANDS` / `_OFF_COMMANDS` macros claim,
  * that every byte equals the matching element of the test's `kOnCommand` / `kOffCommand` array,
  * that the decode consumes the blob exactly - no leftover byte is allowed to hide a wrong header
    width, which is how the first, six-byte-header guess was caught.

The settle times are not decoration: 10 ms after sleep-out, 40 ms after display-off and 160 ms after
sleep-in. A short wait is a dead panel with a healthy link.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DTS = ROOT / 'dts' / 'enchilada.dts'
TEST = ROOT / 'package' / 'test_sdm845dsipanel.c'
HEADER = ROOT / 'package' / 'Sdm845DsiPanel.h'

HEADER_BYTES = 7
EXPECTED = {
    'qcom,mdss-dsi-on-command': {'array': 'kOnCommand', 'macro': 'SDM845_DSI_PANEL_ON_COMMANDS',
                                 'bytes': 103, 'commands': 11, 'wait_ms': 10},
    'qcom,mdss-dsi-off-command': {'array': 'kOffCommand', 'macro': 'SDM845_DSI_PANEL_OFF_COMMANDS',
                                  'bytes': 18, 'commands': 2, 'wait_ms': 200},
}

problems = []


def dts_blob(text, property_name):
    """Return the bytes of one `property = [..];` list from the device tree."""
    start = text.find(property_name)
    if start < 0:
        problems.append(f'{DTS.name}: {property_name} is missing')
        return None
    open_bracket = text.find('[', start)
    if open_bracket < 0:
        problems.append(f'{DTS.name}: {property_name} has no value list')
        return None
    close = text.find(']', open_bracket)
    if close < 0:
        problems.append(f'{DTS.name}: {property_name} is not closed')
        return None
    body = text[open_bracket + 1:close]
    return [int(token, 16) for token in re.findall(r'\b[0-9a-fA-F]{2}\b', body)]


def c_array(text, name):
    """Return the bytes of one `static const uint8_t name[..] = { .. };` initializer."""
    match = re.search(rf'\b{name}\s*\[[^\]]*\]\s*=\s*\{{', text)
    if not match:
        problems.append(f'{TEST.name}: no {name} initializer')
        return None
    close = text.find('}', match.end())
    if close < 0:
        problems.append(f'{TEST.name}: {name} is not closed')
        return None
    body = text[match.end():close]
    return [int(token, 16) for token in re.findall(r'0x([0-9a-fA-F]{2})u?\b', body)]


def macro_value(text, name):
    match = re.search(rf'#define\s+SDM845_DSI_PANEL_{name}\s+(\d+)u?', text)
    return int(match.group(1)) if match else None


def decode(blob, property_name):
    """Walk the blob with the module's header and return the per-command settle times."""
    offset = 0
    waits = []
    while offset < len(blob):
        if offset + HEADER_BYTES > len(blob):
            problems.append(f'{property_name}: header at {offset} runs past the blob '
                            f'({len(blob) - offset} bytes left, want {HEADER_BYTES})')
            return waits
        dtype = blob[offset]
        last = blob[offset + 1]
        channel = blob[offset + 2]
        ack = blob[offset + 3]
        wait_ms = blob[offset + 4]
        length = (blob[offset + 5] << 8) | blob[offset + 6]
        if last != 0x01 or channel != 0x00 or ack != 0x00:
            problems.append(f'{property_name}: command at {offset} has last={last:#04x} '
                            f'channel={channel:#04x} ack={ack:#04x}; the panel declares none of these')
        if length == 0:
            problems.append(f'{property_name}: command at {offset} declares an empty payload')
            return waits
        if offset + HEADER_BYTES + length > len(blob):
            problems.append(f'{property_name}: truncated body at {offset + HEADER_BYTES} '
                            f'(want {length}, have {len(blob) - offset - HEADER_BYTES})')
            return waits
        waits.append((dtype, wait_ms))
        offset += HEADER_BYTES + length
    return waits


def main():
    dts_text = DTS.read_text(encoding='utf-8')
    test_text = TEST.read_text(encoding='utf-8')
    header_text = HEADER.read_text(encoding='utf-8')

    total_bytes = 0
    total_commands = 0
    for property_name, expected in EXPECTED.items():
        blob = dts_blob(dts_text, property_name)
        if blob is None:
            continue
        if len(blob) != expected['bytes']:
            problems.append(f'{property_name}: the device tree has {len(blob)} bytes, '
                            f'the record says {expected["bytes"]}')

        claimed = macro_value(header_text, expected['macro'].replace('SDM845_DSI_PANEL_', ''))
        if claimed != expected['commands']:
            problems.append(f'{HEADER.name}: {expected["macro"]} says {claimed}, '
                            f'the decoded blob has {expected["commands"]} commands')

        array = c_array(test_text, expected['array'])
        if array is None:
            continue
        if len(array) != len(blob):
            problems.append(f'{TEST.name}: {expected["array"]} holds {len(array)} bytes, '
                            f'the device tree has {len(blob)}')
        for index in range(min(len(array), len(blob))):
            if array[index] != blob[index]:
                problems.append(f'{expected["array"]}[{index}] is {array[index]:#04x}, '
                                f'the device tree says {blob[index]:#04x}')
                break

        waits = decode(blob, property_name)
        if len(waits) != expected['commands']:
            problems.append(f'{property_name}: decoded {len(waits)} commands, '
                            f'the record says {expected["commands"]}')
        settle = sum(wait for _, wait in waits)
        if settle != expected['wait_ms']:
            problems.append(f'{property_name}: the settle times add up to {settle} ms, '
                            f'the record says {expected["wait_ms"]}')

        total_bytes += len(blob)
        total_commands += len(waits)

    if problems:
        for problem in problems:
            print('FAIL:', problem)
        print(f'{len(problems)} problem(s) between the board device tree and the DSI command test')
        raise SystemExit(1)

    print(f'ok: {total_bytes} command bytes over {total_commands} commands in the board device tree '
          f'match {TEST.name} byte for byte, and the seven-byte header consumes each blob exactly')
    for property_name, expected in EXPECTED.items():
        print(f'  {property_name}: {expected["bytes"]} bytes, {expected["commands"]} commands, '
              f'{expected["wait_ms"]} ms of settle time')


if __name__ == '__main__':
    main()