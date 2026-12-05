"""Infer which variables hold resource handles (ds_list/map/grid/..., particles, paths, surfaces,
buffers) from how the game's own bytecode creates and destroys them.

Usage: python handle_types.py <data.win> <out.txt>
Writes "name<TAB>type<TAB>scope" lines. Rules, over every code entry's ordered references:
  call <creator>  followed by  var X   ->  X = creator's type   (X = ds_grid_create(...))
  var X  followed by  call <consumer>  ->  X = consumer's type  (ds_grid_destroy(X); first argument
                                                                is pushed last, right before the call)
"""
import bisect
import collections
import struct
import sys

path, out_path = sys.argv[1], sys.argv[2]
data = open(path, "rb").read(0x21C1380)

chunks, off = {}, 8
while off + 8 <= len(data):
    name = data[off:off + 4].decode("latin1")
    size = struct.unpack_from("<I", data, off + 4)[0]
    chunks[name] = (off + 8, size)
    off += 8 + size
    if name == "STRG":
        break


def s_at(ptr):
    return data[ptr:data.index(b"\0", ptr)].decode("utf-8", "replace")


SCOPES = {-1: "self", -2: "other", -5: "global", -6: "builtin", -7: "local", -16: "static"}

refs = []


def walk(first, count, item):
    addr = first
    for _ in range(count):
        refs.append((addr, item))
        addr += struct.unpack_from("<I", data, addr + 4)[0] & 0x07FFFFFF


vo, vs = chunks["VARI"]
p = vo + 12
while p + 20 <= vo + vs:
    nptr, itype, vid, occ, first = struct.unpack_from("<IiiII", data, p)
    if occ:
        walk(first, occ, ("var", s_at(nptr), SCOPES.get(itype, "self")))
    p += 20
fo, _ = chunks["FUNC"]
for i in range(struct.unpack_from("<I", data, fo)[0]):
    nptr, occ, first = struct.unpack_from("<III", data, fo + 4 + 12 * i)
    if occ:
        walk(first, occ, ("call", s_at(nptr), ""))
refs.sort()
addrs = [a for a, _ in refs]

CREATORS = {
    "ds_list_create": "list", "ds_map_create": "map", "ds_grid_create": "grid",
    "ds_queue_create": "queue", "ds_stack_create": "stack", "ds_priority_create": "priority",
    "part_system_create": "part_system", "part_type_create": "part_type", "part_emitter_create": "part_emitter",
    "path_add": "path", "surface_create": "surface", "buffer_create": "buffer",
    "json_decode": "map",
}
CONSUMERS = {}
for t in ("list", "map", "grid", "queue", "stack", "priority"):
    for op in ("destroy", "clear", "add", "size", "find_value", "find_index", "read", "write", "copy",
               "set", "get", "delete", "replace", "exists", "empty", "sort", "shuffle", "insert",
               "width", "height", "resize", "enqueue", "dequeue", "push", "pop", "top", "head", "tail",
               "find_first", "find_last", "find_max", "find_min", "delete_max", "delete_min",
               "set_region", "add_region", "get_max", "get_min", "get_sum", "get_mean", "value_exists",
               "mark_as_list", "mark_as_map", "add_list", "add_map", "set_post_mode"):
        CONSUMERS[f"ds_{t}_{op}"] = t
CONSUMERS.update({
    "part_system_destroy": "part_system", "part_type_destroy": "part_type",
    "part_particles_create": "part_system", "part_system_depth": "part_system",
    "part_system_position": "part_system", "path_delete": "path", "path_clear_points": "path",
    "path_add_point": "path", "surface_free": "surface", "surface_set_target": "surface",
    "surface_exists": "surface", "buffer_delete": "buffer",
})

votes = collections.defaultdict(collections.Counter)
co, _ = chunks["CODE"]
for i in range(struct.unpack_from("<I", data, co)[0]):
    e = struct.unpack_from("<I", data, co + 4 + 4 * i)[0]
    length = struct.unpack_from("<I", data, e + 4)[0]
    start = e + 12 + struct.unpack_from("<i", data, e + 12)[0]
    seq = [it for _, it in refs[bisect.bisect_left(addrs, start):bisect.bisect_left(addrs, start + length)]]
    for k, (kind, name, scope) in enumerate(seq):
        if kind != "call":
            continue
        if name in CREATORS and k + 1 < len(seq) and seq[k + 1][0] == "var":
            votes[(seq[k + 1][1], seq[k + 1][2])][CREATORS[name]] += 1
        if name in CONSUMERS and k > 0 and seq[k - 1][0] == "var":
            votes[(seq[k - 1][1], seq[k - 1][2])][CONSUMERS[name]] += 1

conflicts = 0
with open(out_path, "w", encoding="utf-8") as f:
    for (name, scope), c in sorted(votes.items()):
        if scope in ("local", "builtin"):
            continue
        t, n = c.most_common(1)[0]
        if len(c) > 1:
            conflicts += 1
        f.write(f"{name}\t{t}\t{scope}\n")
print(f"{sum(1 for k in votes if k[1] not in ('local', 'builtin'))} handle variables, {conflicts} with mixed votes")
