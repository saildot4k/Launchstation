"""Guard the fork's public identity while preserving explicit upstream credit."""

from pathlib import Path

root = Path(__file__).resolve().parents[1]

tools = (root / "src/dash_tools.c").read_text(encoding="utf-8")
draw = (root / "src/draw.c").read_text(encoding="utf-8")
browser = (root / "src/dash_browser.c").read_text(encoding="utf-8")
hdd = (root / "src/dash_hdd.c").read_text(encoding="utf-8")
apps = (root / "src/dash_apps.c").read_text(encoding="utf-8")
https = (root / "src/https_client.c").read_text(encoding="utf-8")
issue = (root / ".github/ISSUE_TEMPLATE/issue.yml").read_text(encoding="utf-8")
readme = (root / "README.md").read_text(encoding="utf-8")
credits = (root / "src/dash_info.c").read_text(encoding="utf-8")

assert '"About R3LaunchELF"' in tools
assert "R3LaunchELF %s" in draw
assert "R3LaunchELF cannot open this type of file" in browser
assert "R3LaunchELF cannot open it." in hdd
assert "# App Metadata (title.cfg)" in apps
assert "User-Agent: R3LaunchELF/HTTPS" in https

assert "R3LaunchELF issue report" in issue
assert "saildot4k/R3LaunchELF/issues" in issue
assert "wLaunchELF 4.43x_isr" not in issue
assert "israpps/wLaunchELF_ISR/issues" not in issue

# Rebranding must never erase the project's direct-base attribution.
assert "wLaunchELF_R3Z" in readme
assert "Direct base: wLaunchELF_R3Z" in credits

# Validate the docs website, current repository path, and tab icon.
manifest = (root / "docs-site/manifest.json").read_text(encoding="utf-8")
logo = (root / "docs-site/static/assets/favicon.svg").read_text(encoding="utf-8")
workflow = (root / ".github/workflows/compile.yml").read_text(encoding="utf-8")
assert '"brand": "R3LaunchELF"' in manifest
assert "saildot4k/R3LaunchELF" in manifest
assert "saildot4k.github.io/R3LaunchELF/" in manifest
assert 'viewBox="0 0 64 64"' in logo
assert 'aria-label="R3LaunchELF PS2 towers and orbs"' in logo
# The rolling release publishes the R3LaunchELF-named app packages.
for asset in ("APP_R3LAUNCHELF.psu", "APP_R3LAUNCHELF.zip",
              "APP_R3LAUNCHELF-DS.psu", "APP_R3LAUNCHELF-DS.zip"):
    assert f"            {asset}\n" in workflow, asset
assert "About r3LaunchELF_ATTDASH" not in credits
