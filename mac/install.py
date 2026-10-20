# Installs the Mac map where Steam's Play button can load it.
# The game folder is not changed. Steam's config is written only while Steam is quit.

import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

APP_ID = "281990"
MARKER = "StellarisStartingMap.launch"
OLD_MARK = "stellaris-cheat-menu/steam-launch.sh"
SUPPORT_NAME = "StellarisStartingMap/launch.sh"


def support_dir():
    return Path.home() / "Library/Application Support/StellarisStartingMap"


def launch_script():
    return support_dir() / "launch.sh"


def die(message):
    print(message)
    sys.exit(1)


def running(name):
    result = subprocess.run(["/usr/bin/pgrep", "-x", name], stdout=subprocess.DEVNULL)
    return result.returncode == 0


def unescape(value):
    out = []
    index = 0
    while index < len(value):
        if value[index] == "\\" and index + 1 < len(value):
            out.append(value[index + 1])
            index += 2
        else:
            out.append(value[index])
            index += 1
    return "".join(out)


def escape(value):
    return value.replace("\\", "\\\\").replace('"', '\\"')


def is_ours(value):
    text = value or ""
    return SUPPORT_NAME in text or OLD_MARK in text


def quoted_script(value):
    match = re.match(r'^"([^"]+)"\s+%command%\s*$', value or "")
    if not match:
        return None
    return Path(match.group(1))


def launch_option_value(script):
    return '"%s" %%command%%' % script


def find_matching_brace(text, open_at):
    depth = 0
    index = open_at
    in_string = False
    while index < len(text):
        char = text[index]
        if in_string:
            if char == "\\" and index + 1 < len(text):
                index += 2
                continue
            if char == '"':
                in_string = False
            index += 1
            continue
        if char == '"':
            in_string = True
        elif char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                return index
        index += 1
    return None


def app_span(text):
    lines = text.splitlines(keepends=True)
    starts = []
    pos = 0
    for line in lines:
        starts.append(pos)
        pos += len(line)
    found = []
    for index, line in enumerate(lines):
        if re.match(r'^\s*"%s"\s*$' % APP_ID, line.rstrip("\r\n")) is None:
            continue
        brace = index + 1
        while brace < len(lines) and lines[brace].strip() == "":
            brace += 1
        if brace >= len(lines) or lines[brace].strip() != "{":
            continue
        open_at = starts[brace] + lines[brace].find("{")
        end_at = find_matching_brace(text, open_at)
        if end_at is None:
            return None, "Stellaris entry in Steam's config could not be read."
        block = text[open_at:end_at + 1]
        if '"LastPlayed"' not in block and '"LaunchOptions"' not in block:
            continue
        end_line = text.count("\n", 0, end_at)
        found.append((brace, end_line))
    if len(found) != 1:
        return None, "expected one Stellaris entry, found %d" % len(found)
    return found[0], None


def launch_line(lines, start, end):
    pattern = re.compile(r'^(\s*)"LaunchOptions"(\s+)"((?:\\.|[^"\\])*)"(.*)$')
    for index in range(start, end + 1):
        body = lines[index].rstrip("\r\n")
        match = pattern.match(body)
        if match:
            return index, match
    return None, None


def set_launch_option(text, new_value, clear):
    span, error = app_span(text)
    if error:
        return None, error
    start, end = span
    lines = text.splitlines(keepends=True)
    index, match = launch_line(lines, start, end)
    if match:
        current = unescape(match.group(3))
        if not clear and current and not is_ours(current):
            return None, "foreign"
        ending = "\r\n" if lines[index].endswith("\r\n") else "\n"
        written = "" if clear else new_value
        lines[index] = '%s"LaunchOptions"%s"%s"%s%s' % (
            match.group(1), match.group(2), escape(written), match.group(4), ending)
        return "".join(lines), current
    if clear:
        return text, ""
    indent = "\t"
    for line in lines[start:end]:
        last = re.match(r'^(\s*)"LastPlayed"', line)
        if last:
            indent = last.group(1)
            break
    ending = "\n"
    if lines[end].endswith("\r\n"):
        ending = "\r\n"
    lines.insert(end, '%s"LaunchOptions"\t\t"%s"%s' % (indent, escape(new_value), ending))
    return "".join(lines), ""


def steam_configs():
    root = Path.home() / "Library/Application Support/Steam/userdata"
    if not root.is_dir():
        return []
    return sorted(root.glob("*/config/localconfig.vdf"))


def libraries():
    steam = Path.home() / "Library/Application Support/Steam"
    found = []
    vdf = steam / "steamapps/libraryfolders.vdf"
    if vdf.is_file():
        for match in re.finditer(r'"path"\s+"((?:\\.|[^"\\])*)"', vdf.read_text(errors="replace")):
            path = Path(unescape(match.group(1)))
            if path not in found:
                found.append(path)
    if steam not in found:
        found.insert(0, steam)
    return found


def find_games(given):
    if given:
        binary = Path(given)
        if binary.name != "stellaris":
            binary = binary / "stellaris.app/Contents/MacOS/stellaris"
        if not binary.is_file():
            die("stellaris is not in %s" % given)
        return [binary]
    found = []
    for lib in libraries():
        binary = lib / "steamapps/common/Stellaris/stellaris.app/Contents/MacOS/stellaris"
        if binary.is_file() and binary not in found:
            found.append(binary)
    return found


def run(cmd, cwd, quiet=False):
    result = subprocess.run(
        cmd, cwd=cwd,
        stdout=subprocess.PIPE if quiet else None,
        stderr=subprocess.STDOUT if quiet else None,
        text=True,
    )
    if result.returncode != 0:
        if quiet and result.stdout:
            print(result.stdout, end="" if result.stdout.endswith("\n") else "\n")
        sys.exit(result.returncode)


def write_launch_sh(path):
    lib = path.parent / "libstartmap.dylib"
    text = """#!/bin/bash
# %s
# Steam runs this, then this starts the Paradox launcher. The launcher strips
# DYLD_INSERT_LIBRARIES, and it copies STEAM_DYLD_INSERT_LIBRARIES onto the game.
set -euo pipefail
LIB="%s"
if [ "$#" -lt 1 ]; then
    echo "launch.sh: Steam did not pass the game command" >&2
    exit 1
fi
base="${STEAM_DYLD_INSERT_LIBRARIES-}"
case ":${base}:" in
    *":${LIB}:"*) new="$base" ;;
    "") new="$LIB" ;;
    *) new="${base}:${LIB}" ;;
esac
export STEAM_DYLD_INSERT_LIBRARIES="$new"
{
    echo "steam launch $(date)"
    echo "STEAM_DYLD_INSERT_LIBRARIES=${STEAM_DYLD_INSERT_LIBRARIES}"
    echo "exec: $*"
} >> /tmp/stellaris-steam-launch.log
exec "$@"
""" % (MARKER, lib)
    path.write_text(text)
    os.chmod(path, 0o755)


def build(game, root):
    clang = shutil.which("clang")
    if not clang:
        die("clang was not found. Install the Xcode command line tools, then run this again.")
    check = Path("/tmp/startmap-bindcheck")
    source = root / "bind.c"
    run([clang, "-arch", "arm64", "-DSTARTMAP_BINDCHECK", "-o", str(check), str(source)], root, quiet=True)
    run([str(check), str(game)], root, quiet=True)
    skipped = subprocess.run(
        [str(check), str(game), "ReorderPlayerLocations"], cwd=root,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
    )
    check.unlink(missing_ok=True)
    if skipped.returncode != 0:
        if skipped.stdout:
            print(skipped.stdout, end="" if skipped.stdout.endswith("\n") else "\n")
        die("The safety check failed. Nothing was installed.")
    folder = support_dir()
    folder.mkdir(parents=True, exist_ok=True)
    dylib = folder / "libstartmap.dylib"
    run([
        clang, "-arch", "arm64", "-dynamiclib", "-fobjc-arc", "-lc++",
        "-Wno-deprecated-declarations",
        "-framework", "AppKit", "-framework", "Foundation", "-framework", "CoreVideo",
        "-o", str(dylib),
        str(root / "bind.c"), str(root / "galaxy.mm"), str(root / "startmap.m"),
    ], root)
    run(["/usr/bin/codesign", "-s", "-", str(dylib)], root)
    write_launch_sh(launch_script())


def option_in(text):
    span, error = app_span(text)
    if error:
        return None, error
    lines = text.splitlines(keepends=True)
    _index, match = launch_line(lines, span[0], span[1])
    if not match:
        return "", None
    return unescape(match.group(3)), None


def bridge_old_script(value):
    script = quoted_script(value)
    if script is None or not script.is_file():
        return False
    if script.resolve() == launch_script().resolve():
        return True
    body = script.read_text(errors="replace")
    if MARKER in body and (str(launch_script()) in body or "libstartmap.dylib" in body):
        return True
    if "libcheatmenu.dylib" not in body and OLD_MARK not in body:
        return False
    folder = support_dir()
    backup = folder / "previous-launch.sh"
    remembered = folder / "previous-launch.path"
    if not backup.exists():
        backup.write_bytes(script.read_bytes())
        remembered.write_text(str(script))
    script.write_text(
        "#!/bin/bash\n# %s\nexec \"%s\" \"$@\"\n" % (MARKER, launch_script())
    )
    os.chmod(script, 0o755)
    return True


def restore_previous_launcher():
    folder = support_dir()
    backup = folder / "previous-launch.sh"
    remembered = folder / "previous-launch.path"
    if not backup.is_file() or not remembered.is_file():
        return
    script = Path(remembered.read_text().strip())
    if not script.is_file():
        return
    body = script.read_text(errors="replace")
    if MARKER not in body or str(launch_script()) not in body:
        return
    script.write_bytes(backup.read_bytes())
    os.chmod(script, 0o755)


def configs_with_game():
    usable = []
    for path in steam_configs():
        text = path.read_text(errors="replace")
        value, error = option_in(text)
        if error and error.startswith("expected one Stellaris entry, found 0"):
            continue
        if error:
            die("Could not read %s (%s)." % (path, error))
        usable.append((path, text, value))
    return usable


def write_options(entries, new_value, clear):
    for path, text, current in entries:
        if clear and not is_ours(current):
            continue
        updated, status = set_launch_option(text, new_value, clear)
        if status == "foreign":
            die("Stellaris already has a launch option, and it is not this editor. Install stopped.")
        if updated is None:
            die("Could not update %s (%s)." % (path, status))
        if updated == text:
            continue
        temporary = path.with_name(path.name + ".startmap-tmp")
        temporary.write_text(updated)
        temporary.replace(path)
        check, error = option_in(path.read_text(errors="replace"))
        expect = "" if clear else new_value
        if error or check != expect:
            die("Steam's config did not keep the launch option. %s was left changed." % path)


def install(game, root):
    if running("stellaris"):
        die("Stellaris is running. Close it, then run this again.")
    games = find_games(game)
    if not games:
        die("Stellaris was not found. Wait until Steam finishes installing, then run this again.")
    if len(games) > 1 and not game:
        print("More than one Stellaris folder was found. Run install.command with the stellaris path.")
        for item in games:
            print("  %s" % item)
        sys.exit(1)
    binary = games[0]
    entries = configs_with_game()
    if not entries:
        die("Stellaris is not in this Steam account yet. Start it once from Steam, quit, then run this again.")
    for _path, _text, current in entries:
        if current and not is_ours(current):
            die("Stellaris already has a launch option, and it is not this editor. Install stopped.")
    build(binary, root)
    new_value = launch_option_value(launch_script())
    if running("steam_osx"):
        bridged = False
        for _path, _text, current in entries:
            if current and bridge_old_script(current):
                bridged = True
        print("Installed. Start Stellaris from Steam as usual.")
        if bridged:
            print("Steam is open. Play still uses the launcher it already had, and that launcher now loads this map.")
        else:
            print("Quit Steam, then run install.command again so the Play button loads the map.")
        return
    write_options(entries, new_value, False)
    print("Installed. Start Stellaris from Steam as usual.")
    print("  %s" % binary)


def uninstall():
    if running("stellaris"):
        die("Stellaris is running. Close it, then run this again.")
    if running("steam_osx"):
        die("Quit Steam, then run uninstall.command again.")
    entries = configs_with_game()
    restore_previous_launcher()
    write_options(entries, "", True)
    folder = support_dir()
    if folder.is_dir():
        shutil.rmtree(folder)
    print("Removed the starting map. Steam's Play button no longer loads it.")


def self_test():
    sample = (
        '"apps"\n'
        '{\n'
        '\t"231430"\n'
        '\t{\n'
        '\t\t"LaunchOptions"\t\t"-dev"\n'
        '\t}\n'
        '\t"281990"\n'
        '\t{\n'
        '\t\t"LastPlayed"\t\t"1"\n'
        '\t\t"LaunchOptions"\t\t"\\"/old/stellaris-cheat-menu/steam-launch.sh\\" %command%"\n'
        '\t}\n'
        '}\n'
        '"281990"\t\t"0069"\n'
    )
    new_value = '"/tmp/StellarisStartingMap/launch.sh" %command%'
    updated, current = set_launch_option(sample, new_value, False)
    if current is None or OLD_MARK not in current:
        die("self-test did not read the old option")
    if '"-dev"' not in updated or updated.count('"-dev"') != 1:
        die("self-test changed another game")
    if updated.count(escape(new_value)) != 1:
        die("self-test did not write the new option")
    if '"281990"\t\t"0069"' not in updated:
        die("self-test changed the other Stellaris line")
    foreign, status = set_launch_option(
        sample.replace(OLD_MARK, "something-else.sh"), new_value, False)
    if foreign is not None or status != "foreign":
        die("self-test replaced a foreign option")
    missing = sample.replace('\t\t"LaunchOptions"\t\t"\\"/old/stellaris-cheat-menu/steam-launch.sh\\" %command%"\n', "")
    inserted, _current = set_launch_option(missing, new_value, False)
    if escape(new_value) not in inserted or '"-dev"' not in inserted:
        die("self-test did not add a missing option")
    cleared, _current = set_launch_option(updated, new_value, True)
    if escape(new_value) in cleared:
        die("self-test left the option in place")
    real = Path.home() / "Library/Application Support/Steam/userdata/291560742/config/localconfig.vdf"
    if real.is_file():
        original = real.read_text(errors="replace")
        trial, current = set_launch_option(original, new_value, False)
        if trial is None:
            die("real config was not updated in memory (%s)" % current)
        if not is_ours(current):
            die("real Stellaris launch option is not this editor")
        old_lines = original.splitlines()
        new_lines = trial.splitlines()
        changed = [pair for pair in zip(old_lines, new_lines) if pair[0] != pair[1]]
        if len(old_lines) != len(new_lines) or len(changed) != 1:
            die("real config trial changed %d lines" % len(changed))
        if "LaunchOptions" not in changed[0][0] or "-dev" not in original:
            die("real config trial touched the wrong line")
    print("self-test ok")


def main():
    args = sys.argv[1:]
    if "--self-test" in args:
        self_test()
        return
    root = Path(__file__).resolve().parents[1]
    game = None
    if "--game" in args:
        at = args.index("--game")
        if at + 1 >= len(args):
            die("Missing the path after --game.")
        game = args[at + 1]
    if "--uninstall" in args:
        uninstall()
        return
    if "--build-only" in args:
        games = find_games(game)
        if len(games) != 1:
            die("Build needs one Stellaris binary. Pass --game.")
        build(games[0], root)
        print("built %s" % (support_dir() / "libstartmap.dylib"))
        return
    install(game, root)


if __name__ == "__main__":
    main()
