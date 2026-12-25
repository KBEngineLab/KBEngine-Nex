from pathlib import Path
import sys


if __package__ == "performance":
    # 从 kbe/tools 以 ``-m performance`` 启动时，运行路径需要使用完整包名，
    # 才能解析 Performance 对 kbe/tools/server/runtime 的相对导入。
    engine_root = next(
        (parent for parent in Path(__file__).resolve().parents
         if (parent / "kbe/tools/server/runtime").is_dir()),
        None,
    )
    if engine_root is None:
        from .cli import main
    else:
        sys.path.insert(0, str(engine_root))
        from kbe.tools.performance.cli import main
else:
    from .cli import main


if __name__ == "__main__":
    raise SystemExit(main())
