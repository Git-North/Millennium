#!/bin/sh
# Makes the self-made certificate that the release build signs the launcher with, on your own Mac, and prints the commands
# that give it to GitHub. Why: macOS then knows the app by its certificate, so Screen Recording should stay allowed when
# an update changes the launcher. It is no Apple certificate and proves nothing to other people. Nothing is uploaded
# here, because the key must not pass through anyone else. [Claude Opus 5.5, 2026-12-01]
#
#   make-signing-cert.sh [folder]      default: ~/millennium-signing, which must not exist yet
set -eu
umask 077
dir="${1:-$HOME/millennium-signing}"
repo="${REPO:-Git-North/Millennium}"
name="${NAME:-Millennium Git-North}"   # visible in every signed build
env_name=launcher-signing
[ ! -e "$dir" ] || { echo "error: $dir exists already; a new certificate would make everyone allow the app again" >&2; exit 1; }
mkdir -p "$dir"
cd "$dir"
printf '[req]\ndistinguished_name=dn\nx509_extensions=v3\nprompt=no\n[dn]\nCN=%s\n[v3]\nbasicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=critical,codeSigning\n' "$name" > request.cnf
# Apple's own openssl, because `security import` on the runner cannot read every newer file format.
/usr/bin/openssl rand -hex 24 | tr -d '\n' > password.txt
/usr/bin/openssl req -x509 -newkey rsa:3072 -sha256 -days 7300 -nodes -keyout key.pem -out certificate.pem -config request.cnf 2> /dev/null
/usr/bin/openssl pkcs12 -export -inkey key.pem -in certificate.pem -name "$name" -out launcher.p12 -passout file:password.txt
/usr/bin/openssl base64 -A -in launcher.p12 -out launcher.p12.b64
rm -f key.pem request.cnf
cat <<TEXT
Made in $dir (only you can read it). Back up launcher.p12 and password.txt: if they are lost, everyone has to allow the
app again. Anyone who has them can make a program that macOS takes for this app.

1. An environment that only the default branch may use:
gh api -X PUT repos/$repo/environments/$env_name -F 'deployment_branch_policy[protected_branches]=false' -F 'deployment_branch_policy[custom_branch_policies]=true'
gh api -X POST repos/$repo/environments/$env_name/deployment-branch-policies -f name=lbk-macos

2. The two secrets:
gh secret set LAUNCHER_P12 --repo $repo --env $env_name < "$dir/launcher.p12.b64"
gh secret set LAUNCHER_P12_PASSWORD --repo $repo --env $env_name < "$dir/password.txt"

3. Switch signing on:
gh variable set LAUNCHER_SIGNING --repo $repo --body on
TEXT
