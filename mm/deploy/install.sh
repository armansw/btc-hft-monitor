#!/bin/bash
# Build and install on Ubuntu 24.04. Run as root from the repository root: mm/deploy/install.sh mm/binance-testnet.json
# Installs, but starts nothing.
set -euo pipefail
config=${1:?usage: mm/deploy/install.sh CONFIG.json}
here=$(cd "$(dirname "$0")/.." && pwd)
apt-get update
apt-get install -y g++ make chrony libboost-dev nlohmann-json3-dev libsecp256k1-dev libsimdjson-dev libzstd-dev libssl-dev
make -C "$here" mm
id mm >/dev/null 2>&1 || useradd --system --home /var/lib/mm --shell /usr/sbin/nologin mm
install -d /opt/mm /etc/mm
install -m 755 "$here/mm" /opt/mm/mm
install -m 644 "$config" /etc/mm/config.json
[ -e /etc/mm/env ] || install -m 600 "$here/deploy/env.example" /etc/mm/env
install -m 644 "$here"/deploy/mm*.service /etc/systemd/system/
systemctl daemon-reload
systemctl enable --now chrony
echo "Installed, nothing started. Record: systemctl enable --now mm-record. Trade: keys into /etc/mm/env, then systemctl enable --now mm mm-guard"
