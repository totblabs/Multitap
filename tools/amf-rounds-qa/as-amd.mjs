// On GitHub's copy of the source only: Windows' software renderer is taken for an AMD card. node as-amd.mjs <src folder>
import { readFileSync, writeFileSync } from 'node:fs'; import { join } from 'node:path';
const src = process.argv[2]; let changed = 0;
const edit = (name, pairs) => { const file = join(src, name); let text = readFileSync(file, 'utf8'); for (const [from, to, times] of pairs) { const parts = text.split(from); if (parts.length - 1 !== times) throw Error(`${name}: ${parts.length - 1} times, not ${times}: ${from}`); text = parts.join(to); changed += times; console.log(`${name}: ${times} x ${from} -> ${to}`); } writeFileSync(file, text); };
edit('media.cpp', [['D3D_DRIVER_TYPE_HARDWARE', 'D3D_DRIVER_TYPE_WARP', 2], ['DXGI_ADAPTER_FLAG_SOFTWARE', '0u', 3], ['description.VendorId!=wanted.vendorId', '0x1002u!=wanted.vendorId', 1]]);
edit('gpu_h264.cpp', [['if (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;', '', 1], ['value.vendorId = description.VendorId;', 'value.vendorId = 0x1002;', 1]]);
edit('gpu_h264_amf.cpp', [['actual.VendorId != selected.vendorId', '0x1002u != selected.vendorId', 1], ['actual.VendorId == adapter.vendorId', '0x1002u == adapter.vendorId', 1], ['!(actual.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)', 'true', 1]]);
console.log(`${changed} places`);
