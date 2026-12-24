"""
extractor/extract.py

Entry point. Wires compile_db -> walker -> binary backend -> merge -> JSON.

Subcommands
===
Phase 1 runs the libclang AST walk, writes ast_manifest.json and
        augment_generated_registry.cpp. Runs pre-build.

Phase 2 loads ast_manifest.json, extracts RVAs from the built binary,
        merges, and packs. Runs POST_BUILD.

Most consumers will just use augment_manifest (Located in `cmake/AugmentManifest.cmake`) # noqa # fmt: skip

Usage
===
# Phase 1 (pre-build)
python -m extractor.extract phase1 \\
    --compile-commands build/compile_commands.json \\
    --project-root     . \\
    --ast-out          build/ast_manifest.json \\
    --registry-out     src/augment_generated_registry.cpp

# Phase 2 (post-build)
python -m extractor.extract phase2 \\
    --ast-manifest build/ast_manifest.json \\
    --binary       build/game.elf \\
    --output       build/augment.bin

# Add --pdb-signatures --debug-format pdb to extract signatures from a PDB.
"""
from __future__ import annotations

import argparse
import json
import os
import sys
from pathlib import Path
from typing import Dict, Optional, Tuple, List

from extractor.utility.exclude import is_excluded


_KEY_FIELD = {"functions": "mangled", "structs": "name", "enums": "name", "typedefs": "alias"} # noqa # fmt: skip


def _richness(fn: dict) -> int:
    return (
        bool(fn.get("loc")) +
        bool(fn.get("self_view")) +
        bool(fn.get("member"))
    )


def _struct_score(s: dict) -> int:
    fields = s.get("fields") or []
    if any((f.get("offset") is None or f.get("offset") < 0) for f in fields):
        return 0
    return 1 + int(s.get("size") or 0) + len(fields)


def _score(key: str, record: dict) -> int:
    if key == "functions":
        return _richness(record)
    if key == "structs":
        return _struct_score(record)
    return 0


def _require_libclang() -> None:
    try:
        import clang.cindex  # noqa: F401
    except ImportError:
        sys.exit(
            "[extract] Requires the libclang Python bindings.\n"
            "  pip install libclang"
        )


def _select_backend(binary_path: str, debug_format: str | None, debug_reader: str | None = None):
    ext = Path(binary_path).suffix.lower()
    fmt = debug_format or ("pdb" if ext == ".pdb" else "dwarf")

    if fmt == "pdb":
        from extractor.binary.pdb import PdbBackend
        return PdbBackend(reader=debug_reader)
    elif fmt == "dwarf":
        from extractor.binary.dwarf import DwarfBackend
        return DwarfBackend(reader=debug_reader)
    else:
        sys.exit(f"[extract] unknown --debug-format {fmt!r} (expected dwarf or pdb)") # noqa # fmt: skip


_EMPTY: dict = {"structs": (), "functions": (), "enums": (), "typedefs": ()}


def _walk_one(args: Tuple[str, List[str], str, Optional[str],
                          tuple[str, ...], tuple[str, ...]]) -> dict:
    source_file, flags, project_root, pch_path, \
        exclude_prefixes, exclude_substrs = args

    from extractor.ast_walk.walker import set_project_root, walk
    set_project_root(project_root)

    try:
        result = walk(source_file, flags, pch_path=pch_path,
                      exclude_prefixes=exclude_prefixes,
                      exclude_substrs=exclude_substrs)
        result["_errors"] = []
        return result
    except RuntimeError as exc:
        return {**_EMPTY, "_errors": [f"{source_file}: {exc}"]}
    except Exception as exc:
        return {**_EMPTY, "_errors": [f"{source_file}: {type(exc).__name__}: {exc}"]}


def phase1(
    compile_commands_path: str,
    project_root: str,
    ast_out: str,
    registry_out: Optional[str] = None,
    jobs: int | None = None,
    log_file: Optional[str] = None,
    verbose: bool = False,
    exclude_prefixes: tuple[str, ...] = (),
    exclude_substrs: tuple[str, ...] = (),
    exclude_paths: tuple[str, ...] = (),
    pch_out: Optional[str] = None,
) -> Dict:
    from extractor.logger import configure, get_logger
    configure(
        level="DEBUG" if verbose else "WARNING",
        log_file=log_file,
        verbose=verbose,
        enabled=bool(log_file or verbose),
    )
    log = get_logger("extract.phase1")

    _require_libclang()

    from extractor.ast_walk.walker import set_project_root
    set_project_root(project_root)

    from extractor.ast_walk.compile_db import load as load_compile_db
    log.info("loading compile_commands: %s", compile_commands_path)
    flag_map = load_compile_db(compile_commands_path)
    if not flag_map:
        log.warning("[extract] Warning: compile_commands.json is empty. No files to walk.")

    pch_path = None
    if pch_out:
        from extractor.ast_walk.pch import build_pch
        representative_flags = next(iter(flag_map.values()), [])
        pch_path = build_pch(
            project_root=project_root,
            output_pch=pch_out,
            compile_commands_path=compile_commands_path,
            compile_flags=representative_flags,
            flag_map=flag_map,
            exclude_paths=exclude_paths,
        )
        if pch_path:
            log.info("PCH ready: %s", pch_path)
        else:
            log.warning("PCH build failed, continuing without it")

    combined: Dict[str, list] = {"structs": [], "functions": [], "enums": [], "typedefs": []}
    seen_index: Dict[str, Dict[str, int]] = {k: {} for k in combined}
    richness_cache: Dict[str, List[int]] = {k: [] for k in combined}

    workers = jobs or int(os.environ.get("AUGMENT_JOBS") or 0) or max(1, round(os.cpu_count() / 2))
    items = [
            (src, flags, project_root, pch_path,
             exclude_prefixes, exclude_substrs)
            for src, flags in flag_map.items()
            if not is_excluded(src, exclude_paths)
        ]
    total = len(items)
    chunksize = max(4, total // (workers * 8))
    skipped = 0

    log.info("walking %d TUs with %d workers (chunksize=%d)", total, workers, chunksize)

    from extractor.utility.spinner import Progress
    from multiprocessing import Pool

    with Progress("TUs", total=total) as progress:
        with Pool(processes=workers) as pool:
            for result in pool.imap_unordered(_walk_one, items, chunksize=chunksize):
                progress.increment()
                for err in result.pop("_errors", []):
                    log.error(err)
                try:
                    if not any(result.values()):
                        skipped += 1
                        continue
                    for key in combined:
                        for record in result[key]:
                            dk = record.get(_KEY_FIELD.get(key, ""), "")
                            if not dk:
                                continue
                            existing = seen_index[key].get(dk)
                            if existing is None:
                                seen_index[key][dk] = len(combined[key])
                                combined[key].append(record)
                                richness_cache[key].append(_score(key, record))
                            else:
                                r = _score(key, record)
                                if r > richness_cache[key][existing]:
                                    combined[key][existing] = record
                                    richness_cache[key][existing] = r
                except Exception as exc:
                    log.error("merge error: %s: %s", type(exc).__name__, exc)
                    skipped += 1

    if skipped:
        msg = (
            f"[extract] Warning: {skipped}/{total} TUs were skipped or empty. "
            + (f"See {log_file}" if log_file else "Rerun with --log-file <path> to capture details.") # noqa # fmt: skip
        )
        log.warning(msg)
        print(msg, file=sys.stderr)

    log.info(
        "walk complete: structs=%d functions=%d enums=%d typedefs=%d",
        len(combined["structs"]), len(combined["functions"]),
        len(combined["enums"]), len(combined["typedefs"]),
    )

    ast_path = Path(ast_out)
    ast_path.parent.mkdir(parents=True, exist_ok=True)
    with open(ast_path, "w", encoding="utf-8") as f:
        json.dump(combined, f, indent=2)

    summary = (
        f"[extract] Phase 1: {len(combined['functions'])} fns, "
        f"{len(combined['structs'])} structs, "
        f"{len(combined['enums'])} enums, "
        f"{len(combined['typedefs'])} typedefs "
        f"-> {ast_path}"
    )
    print(summary)
    log.info(summary)

    """
    if registry_out:
        from extractor.codegen.registry import generate_registry
        generate_registry(combined, registry_out)
    """

    return combined


def _apply_struct_layouts(structs: List[dict], layouts: Dict[str, dict]) -> Dict[str, int]:
    stats = {"structs": 0, "overridden": 0, "filled": 0, "sizes": 0, "kept": 0}
    for s in structs:
        lay = layouts.get(s.get("name"))
        if not lay:
            stats["kept"] += 1
            continue
        lfields = lay.get("fields") or {}
        touched = False
        for f in s.get("fields") or []:
            entry = lfields.get(f.get("name"))
            new_off = _layout_field_offset(entry)
            if new_off is None:
                continue
            old = f.get("offset")
            if old is None or old < 0:
                f["offset"] = new_off
                stats["filled"] += 1
                touched = True
                kind = _layout_field_kind(entry)
                if kind and (not f.get("kind") or f.get("kind") == "ptr"):
                    f["kind"] = kind
            elif old != new_off:
                f["offset"] = new_off
                stats["overridden"] += 1
                touched = True
        new_size = lay.get("size")
        if isinstance(new_size, int) and new_size > 0 and (s.get("size") or 0) != new_size:
            s["size"] = new_size
            stats["sizes"] += 1
            touched = True
        if touched:
            stats["structs"] += 1
    return stats


def _layout_field_offset(entry) -> Optional[int]:
    if isinstance(entry, int):
        return entry if entry >= 0 else None
    if isinstance(entry, dict):
        off = entry.get("offset")
        if isinstance(off, int) and off >= 0:
            return off
    return None


def _layout_field_kind(entry, default: str = "i32") -> str:
    if isinstance(entry, dict):
        kind = entry.get("kind")
        if isinstance(kind, str) and kind:
            return kind
    return default


def _collect_struct_views(manifest: Dict) -> set[str]:
    views: set[str] = set()
    for fn in manifest.get("functions", []):
        self_view = (fn.get("self_view") or "").strip()
        if self_view:
            views.add(self_view)
        ret = (fn.get("ret") or "").strip()
        if ret.startswith("struct:"):
            views.add(ret[len("struct:"):].strip())
        elif ret.endswith("*"):
            pointee = ret[:-1].strip().removeprefix("const ").strip()
            if pointee:
                views.add(pointee)
        for arg in fn.get("args") or []:
            view = (arg.get("view") or "").strip()
            if view:
                views.add(view)
    return views


def _inject_missing_structs(structs: List[dict], layouts: Dict[str, dict], views: set[str]) -> int:
    existing = {s.get("name") for s in structs}
    added = 0
    pending = sorted(views)
    for name in pending:
        if not name or name in existing:
            continue
        lay = layouts.get(name)
        if not lay:
            continue
        fields_out = []
        for fname, entry in (lay.get("fields") or {}).items():
            off = _layout_field_offset(entry)
            if off is None:
                continue
            kind = _layout_field_kind(entry)
            view = entry.get("view", "") if isinstance(entry, dict) else ""
            if kind.startswith("struct:"):
                pending.append(view)
            field = {
                "name": fname,
                "offset": off,
                "kind": kind,
                "len": entry.get("len", -1) if isinstance(entry, dict) else -1,
                "view": view if isinstance(view, str) else "",
            }
            fields_out.append(field)
        if not fields_out:
            continue
        structs.append({
            "name": name,
            "size": lay.get("size") or 0,
            "fields": fields_out,
        })
        existing.add(name)
        added += 1
    return added


# Phase 2: binary backend + merge + pack
def phase2(
    ast_manifest_path: str,
    binary_path: str,
    output_path: str,
    debug_format: str | None = None,
    log_file: Optional[str] = None,
    verbose: bool = False,
    exclude_prefixes: tuple[str, ...] = (),
    exclude_substrs: tuple[str, ...] = (),
    exclude_paths: tuple[str, ...] = (),
    pdb_signatures: bool = False,
    debug_reader: str | None = None,
) -> Dict:
    """
    Load the ast_manifest.json produced by phase1, extract RVAs from the
    built binary, merge, and pack the final manifest.

    Returns the merged manifest dict.
    """
    from extractor.logger import configure, get_logger
    configure(
        level="DEBUG" if verbose else "WARNING",
        log_file=log_file,
        verbose=verbose,
        enabled=bool(log_file or verbose),
    )
    log = get_logger("extract.phase2")

    log.info("loading ast manifest: %s", ast_manifest_path)
    with open(ast_manifest_path, "r", encoding="utf-8") as f:
        ast = json.load(f)

    log.info("extracting RVAs from %s", binary_path)
    backend = _select_backend(binary_path, debug_format, debug_reader)
    signatures = None
    if pdb_signatures:
        if backend.name != "pdb":
            sys.exit(
                "[extract] --pdb-signatures requires --debug-format pdb "
                "(or a .pdb input when the format is inferred)"
            )
        signatures = backend.extract_function_signatures(binary_path)
        log.info("got %d PDB function signatures", len(signatures))
    rva_map = backend.extract_rvas(binary_path)
    log.info("got %d RVA entries", len(rva_map))

    from extractor.merge import merge
    manifest = merge(ast, rva_map, exclude_prefixes=exclude_prefixes,
                     exclude_substrs=exclude_substrs,
                     pdb_signatures=signatures)

    struct_layouts = backend.extract_struct_layouts(binary_path)
    if struct_layouts:
        stats = _apply_struct_layouts(manifest["structs"], struct_layouts)
        added = _inject_missing_structs(
            manifest["structs"],
            struct_layouts,
            _collect_struct_views(manifest),
        )
        layout_summary = (
            f"[extract] {backend.name} struct layouts: "
            f"{stats['structs']} structs corrected "
            f"({stats['overridden']} member offsets overridden, "
            f"{stats['filled']} filled, {stats['sizes']} sizes), "
            f"{stats['kept']} structs kept AST-only, "
            f"{added} injected"
        )
        print(layout_summary)
        log.info(layout_summary)

    identity = backend.image_identity(binary_path)
    if identity:
        manifest.setdefault("globals", []).extend([
            {"name": "__augment_pdb_guid_lo", "kind": "augment_identity",
             "addr": hex(identity["guid_lo"])},
            {"name": "__augment_pdb_guid_hi", "kind": "augment_identity",
             "addr": hex(identity["guid_hi"])},
            {"name": "__augment_pdb_age", "kind": "augment_identity",
             "addr": hex(identity["age"])},
        ])
        log.info("stamped image identity: guid %016x%016x age %d",
                 identity["guid_lo"], identity["guid_hi"], identity["age"])
    else:
        log.warning("no image identity available; manifest will not be verifiable at runtime")

    from extractor.output.pack import pack
    out = Path(output_path)
    out.parent.mkdir(parents=True, exist_ok=True)
    json_path = out.with_suffix(".json")
    with open(json_path, "w", encoding="utf-8") as f:
        f.write(json.dumps(manifest))
    with open(out, "wb") as f:
        f.write(pack(manifest))

    summary = (
        f"[extract] Phase 2: {len(manifest['functions'])} fns "
        f"({sum(1 for fn in manifest['functions'] if fn['rva'] is not None)} with RVA), " # noqa # fmt: skip
        f"{len(manifest['structs'])} structs, "
        f"{len(manifest['enums'])} enums, "
        f"{len(manifest['typedefs'])} typedefs "
        f"-> {json_path}, {out}"
    )
    print(summary)
    log.info(summary)

    return manifest


def _add_common_args(p: argparse.ArgumentParser) -> None:
    """Logging/filtering flags shared by all subcommands."""
    p.add_argument("--exclude-prefix", dest="exclude_prefixes",
                   action="append", default=[],
                   help="Exclude functions whose demangled name starts with this prefix (repeatable)") # noqa # fmt: skip
    p.add_argument("--exclude-substr", dest="exclude_substrs",
                   action="append", default=[],
                   help="Exclude symbols whose demangled name contains this substring (repeatable)") # noqa # fmt: skip
    p.add_argument("--log-file", dest="log_file", default=None,
                   help="Write structured log output to this file")
    p.add_argument("--verbose", "-v", action="store_true", default=False,
                   help="Set log level to DEBUG (very noisy; pair with --log-file)") # noqa # fmt: skip
    p.add_argument("--exclude-path", dest="exclude_paths",
               action="append", default=[],
               help="Exclude any cursor whose path contains this fragment (repeatable)") # noqa # fmt: skip


def _build_parser() -> argparse.ArgumentParser:
    root = argparse.ArgumentParser(
        prog="extract",
        description="Extract a function/type manifest from a binary and its sources.", # noqa # fmt: skip
    )
    sub = root.add_subparsers(dest="subcommand")

    # Phase 1
    p1 = sub.add_parser("phase1", help="AST walk (pre-build). Writes ast_manifest.json and optional registry codegen.") # noqa # fmt: skip
    p1.add_argument("--compile-commands", required=True, dest="compile_commands", # noqa # fmt: skip
                    help="Path to compile_commands.json")
    p1.add_argument("--project-root", dest="project_root", default=None,
                    help="Project root directory for filtering system headers")
    p1.add_argument("--ast-out", required=True, dest="ast_out",
                    help="Path to write the AST manifest JSON (no RVAs)")
    p1.add_argument("--registry-out", dest="registry_out", default=None,
                    help="Path to write augment_generated_registry.cpp (optional)") # noqa # fmt: skip
    p1.add_argument("--jobs", "-j", type=int, default=None,
                    help="Parallel worker count (default: cpu_count / 2)")
    p1.add_argument("--pch", dest="pch_out", default=None,
                    help="Path to write/reuse the precompiled header (.pch). "
                        "Skips rebuild if compile_commands.json is unchanged.")
    _add_common_args(p1)

    # Phase 2
    p2 = sub.add_parser("phase2", help="Binary RVA extraction + merge + pack (post-build).") # noqa # fmt: skip
    p2.add_argument("--ast-manifest", required=True, dest="ast_manifest",
                    help="Path to ast_manifest.json produced by phase1")
    p2.add_argument("--binary", required=True,
                    help="Path to the compiled binary or .pdb file")
    p2.add_argument("--output", required=True,
                    help="Path to write the final manifest (.bin + .json)")
    p2.add_argument("--debug-format", dest="debug_format",
                    choices=["dwarf", "pdb"], default=None,
                    help="Force debug-info format (inferred from extension if omitted)") # noqa # fmt: skip
    p2.add_argument("--pdb-signatures", action="store_true", default=False,
                    help="Extract function signatures from the PDB (requires PDB debug info)")
    p2.add_argument("--debug-reader", dest="debug_reader", default=None,
                    help="Path to augment-debug-reader; reads DWARF and PDB symbols without the llvm dump tools")
    _add_common_args(p2)

    return root


def main(argv: list | None = None) -> None:
    args = _build_parser().parse_args(argv)

    if args.subcommand == "phase1":
        phase1(
            compile_commands_path=args.compile_commands,
            project_root=args.project_root or ".",
            ast_out=args.ast_out,
            registry_out=args.registry_out,
            jobs=args.jobs,
            log_file=args.log_file,
            verbose=args.verbose,
            exclude_prefixes=tuple(args.exclude_prefixes),
            exclude_substrs=tuple(args.exclude_substrs),
            exclude_paths=tuple(args.exclude_paths),
            pch_out=args.pch_out,
        )

    elif args.subcommand == "phase2":
        phase2(
            ast_manifest_path=args.ast_manifest,
            binary_path=args.binary,
            output_path=args.output,
            debug_format=args.debug_format,
            log_file=args.log_file,
            verbose=args.verbose,
            exclude_prefixes=tuple(args.exclude_prefixes),
            exclude_substrs=tuple(args.exclude_substrs),
            exclude_paths=tuple(args.exclude_paths),
            pdb_signatures=args.pdb_signatures,
            debug_reader=args.debug_reader,
        )


if __name__ == "__main__":
    main()
