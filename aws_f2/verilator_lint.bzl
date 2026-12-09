"""Lightweight Verilator --lint-only test rule for AWS F2 shell integration."""

load("@rules_verilog//verilog:defs.bzl", "VerilogInfo")


def _collect_verilog(root_info, srcs, includes):
    for info in root_info.deps.to_list() + [root_info]:
        for f in info.srcs.to_list():
            srcs.append(f)
        for f in info.hdrs.to_list():
            srcs.append(f)
        for f in info.data.to_list():
            srcs.append(f)
        for inc in info.includes.to_list():
            includes[inc] = True


def _verilator_lint_test_impl(ctx):
    toolchain = ctx.toolchains["@rules_verilator//verilator:toolchain_type"]
    info = ctx.attr.module[VerilogInfo]

    all_files = []
    includes = {}
    _collect_verilog(info, all_files, includes)

    sv_files = []
    seen_sv = {}
    for f in all_files:
        if f.extension in ("sv", "v"):
            if f.path not in seen_sv:
                seen_sv[f.path] = True
                sv_files.append(f)
        elif f.extension in ("vh", "svh", "inc"):
            includes[f.dirname] = True

    verilator_bin = toolchain.verilator
    # Use short_path inside runfiles for test execution.
    inc_flags = ["-I" + inc for inc in sorted(includes.keys())]
    sv_paths = [f.short_path for f in sv_files]

    # Note: external repo paths in runfiles use "../<repo>/..." relative to _main
    # whereas f.dirname uses "external/<repo>/...". Compute runfiles-safe include dirs.
    rf_includes = {}
    for f in all_files:
        if f.extension in ("vh", "svh", "inc"):
            d = f.short_path.rsplit("/", 1)[0] if "/" in f.short_path else "."
            rf_includes[d] = True
    for inc in includes.keys():
        if not inc.startswith("external/"):
            rf_includes[inc] = True

    cmd_parts = [
        '"$VERILATOR_BIN"',
        "--no-std",
        "--lint-only",
        "--top-module",
        ctx.attr.top_module,
    ]
    cmd_parts.extend(ctx.attr.vopts)
    for w in ctx.files.waivers:
        cmd_parts.append('"{}"'.format(w.short_path))
    for inc in sorted(rf_includes.keys()):
        cmd_parts.append('"-I{}"'.format(inc))
    for path in sv_paths:
        cmd_parts.append('"{}"'.format(path))

    script = ctx.actions.declare_file(ctx.label.name + ".sh")
    ctx.actions.write(
        output = script,
        content = "\n".join([
            "#!/usr/bin/env bash",
            "set -euo pipefail",
            'VERILATOR_BIN="{}"'.format(verilator_bin.short_path),
            " ".join(cmd_parts),
            'echo "PASS: Verilator lint clean for {}"'.format(ctx.attr.top_module),
        ]) + "\n",
        is_executable = True,
    )

    runfiles = ctx.runfiles(
        files = all_files + ctx.files.waivers + [verilator_bin],
        transitive_files = toolchain.all_files,
    )
    return [DefaultInfo(executable = script, runfiles = runfiles)]


verilator_lint_test = rule(
    implementation = _verilator_lint_test_impl,
    test = True,
    attrs = {
        "module": attr.label(
            mandatory = True,
            providers = [VerilogInfo],
        ),
        "top_module": attr.string(mandatory = True),
        "vopts": attr.string_list(default = ["-Wall"]),
        "waivers": attr.label_list(allow_files = [".vlt"], default = []),
    },
    toolchains = ["@rules_verilator//verilator:toolchain_type"],
)
