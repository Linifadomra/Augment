def is_excluded(src: str, exclude_paths: tuple[str, ...]) -> bool:
    norm_src = src.replace("\\", "/")
    return any(frag.replace("\\", "/") in norm_src for frag in exclude_paths)
