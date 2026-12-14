#!/usr/bin/env python3
"""Read-only inspection of inline FIT/DTB data; Python 3.5+, no dtc dependency.

Usage: python3 07_inspect_boot.py /path/images/linux/image.ub
Prints build-artifact facts only, not proof of running DT or MMC enumeration.
"""
import hashlib
import json
import struct
import sys
from pathlib import Path


def need(condition, message):
    if not condition:
        raise ValueError(message)


def parse_fdt(data):
    need(len(data) >= 40, 'short FDT header')
    magic, total, structure, strings, _, version, compatible, _, ns, nt = struct.unpack_from('>10I', data)
    need(magic == 0xd00dfeed, 'not an FDT/FIT binary')
    need(version >= 17 and compatible <= 17, 'unsupported FDT version')
    need(40 <= total <= len(data), 'FDT total size')
    need(40 <= structure <= total - nt and 40 <= strings <= total - ns, 'FDT region bounds')
    table = data[strings:strings + ns]
    pos, end, stack, nodes = structure, structure + nt, [], {}
    while pos + 4 <= end:
        token = struct.unpack_from('>I', data, pos)[0]
        pos += 4
        if token == 1:
            zero = data.find(b'\0', pos, end)
            need(zero >= pos, 'unterminated node name')
            name = data[pos:zero].decode('ascii')
            need('/' not in name and (stack or name == ''), 'invalid node name/root')
            path = '/' if not stack else stack[-1].rstrip('/') + '/' + name
            need(path not in nodes, 'duplicate node path')
            nodes[path] = {}
            stack.append(path)
            pos = (zero + 4) & ~3
        elif token == 2:
            need(bool(stack), 'unbalanced node end')
            stack.pop()
        elif token == 3:
            need(bool(stack) and pos + 8 <= end, 'property header bounds')
            length, offset = struct.unpack_from('>II', data, pos)
            pos += 8
            need(offset < len(table) and pos + length <= end, 'property bounds')
            zero = table.find(b'\0', offset)
            need(zero >= offset, 'property name bounds')
            name = table[offset:zero].decode('ascii')
            need(name not in nodes[stack[-1]], 'duplicate property')
            nodes[stack[-1]][name] = data[pos:pos + length]
            pos = (pos + length + 3) & ~3
        elif token == 4:
            pass
        elif token == 9:
            need(not stack and '/' in nodes, 'unbalanced FDT')
            return nodes
        else:
            raise ValueError('unknown FDT token {}'.format(token))
    raise ValueError('FDT missing end token')


def text(value):
    return value.rstrip(b'\0').decode('utf-8', errors='replace')


def cells(value):
    need(len(value) % 4 == 0, 'unaligned cells')
    return ['0x{:x}'.format(n) for n in struct.unpack('>{}I'.format(len(value) // 4), value)]


def inspect(image):
    fit = parse_fdt(image)
    config_name = text(fit.get('/configurations', {}).get('default', b''))
    need(bool(config_name) and '/' not in config_name, 'FIT default configuration missing/invalid')
    config = fit.get('/configurations/' + config_name)
    need(config is not None, 'FIT default configuration not found')
    selected, payloads = {}, {}
    for role in ('kernel', 'fdt', 'ramdisk'):
        if role not in config:
            continue
        name = text(config[role])
        need(bool(name) and '/' not in name, 'invalid FIT image reference')
        path = '/images/' + name
        node = fit.get(path, {})
        need('data' in node, 'FIT image is missing inline data: ' + path)
        payload = node['data']
        hashes = []
        for hp, hn in fit.items():
            if hp.rsplit('/', 1)[0] == path and text(hn.get('algo', b'')) == 'sha256':
                need(hashlib.sha256(payload).digest() == hn.get('value'), 'FIT SHA256 mismatch: ' + path)
                hashes.append(hp)
        selected[role] = dict(node=name, type=text(node.get('type', b'')),
                              compression=text(node.get('compression', b'')),
                              bytes=len(payload), sha256=hashlib.sha256(payload).hexdigest(),
                              verified_sha256_nodes=hashes)
        payloads[role] = payload
    need('fdt' in selected and selected['fdt']['compression'] == 'none', 'expected uncompressed embedded DTB')
    dt = parse_fdt(payloads['fdt'])
    chosen = dt.get('/chosen', {})
    aliases = {k: text(v) for k, v in dt.get('/aliases', {}).items() if k.startswith('mmc')}
    sd_nodes = []
    for alias, path in sorted(aliases.items()):
        n = dt.get(path, {})
        sd_nodes.append(dict(alias=alias, path=path, status=text(n.get('status', b'(absent)')),
                             compatible=text(n.get('compatible', b''))))
    ba_nodes = []
    for path, node in sorted(dt.items()):
        if path.endswith('@80000000') or path.endswith('@80010000'):
            row = dict(path=path, compatible=text(node.get('compatible', b'')),
                       status=text(node.get('status', b'(absent)')),
                       clock_names=text(node.get('clock-names', b'')))
            for prop in ('reg', 'interrupts', 'interrupt-parent', 'clocks'):
                if prop in node:
                    row[prop] = cells(node[prop])
            ba_nodes.append(row)
    return dict(status='BUILD_ARTIFACT_INSPECTION_ONLY', fit_sha256=hashlib.sha256(image).hexdigest(),
                default_configuration=config_name, selected_images=selected,
                embedded_dtb_sha256=hashlib.sha256(payloads['fdt']).hexdigest(),
                chosen_bootargs=text(chosen.get('bootargs', b'')),
                chosen_stdout_path=text(chosen.get('stdout-path', b'')),
                mmc_aliases=sd_nodes, ba_nodes=ba_nodes,
                note='U-Boot may modify bootargs; actual MMC enumeration requires board evidence.')


if __name__ == '__main__':
    try:
        need(len(sys.argv) == 2, 'usage: 07_inspect_boot.py /path/image.ub')
        path = Path(sys.argv[1])
        need(0 < path.stat().st_size <= 256 * 1024 * 1024, 'FIT file size limit')
        print(json.dumps(inspect(path.read_bytes()), indent=2, ensure_ascii=False))
    except Exception as exc:
        print('INSPECTION_FAILED: {}'.format(exc), file=sys.stderr)
        sys.exit(2)
