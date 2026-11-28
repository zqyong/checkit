#!/usr/bin/env bash
# Deploy (or update) the companion on the Lightsail instance created by Terraform.
# Idempotent. Secrets (.env, device registry) travel over SSH only, never via Terraform.
#
#   cd projects/inspector/deploy/lightsail && ./deploy.sh
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
PROJECT="$(cd "$HERE/../.." && pwd)"
COMPANION="$PROJECT/companion"

IP="$(terraform -chdir="$HERE" output -raw static_ip)"
HOST="$(terraform -chdir="$HERE" output -raw hostname)"
SSH=(ssh -o StrictHostKeyChecking=accept-new -o ConnectTimeout=15 "ubuntu@$IP")

[ -f "$COMPANION/.env" ] || { echo "missing $COMPANION/.env" >&2; exit 1; }

echo "==> waiting for the instance (cloud-init) at $IP"
for i in $(seq 1 30); do
  "${SSH[@]}" true 2>/dev/null && break
  sleep 10
done
"${SSH[@]}" "cloud-init status --wait >/dev/null; cloud-init status"

echo "==> syncing code"
rsync -az --delete --rsync-path="sudo rsync" \
  --exclude '.env' --exclude 'data/' --exclude '.venv/' --exclude '__pycache__/' \
  --exclude '.pytest_cache/' --exclude 'tests/' \
  "$COMPANION" "$PROJECT/checklists" "ubuntu@$IP:/opt/inspect-companion/"
"${SSH[@]}" "sudo chown -R inspect:inspect /opt/inspect-companion"

echo "==> writing /etc/inspect-companion/.env (server overrides appended)"
{
  grep -vE '^(DATA_DIR|CHECKLIST_FILE)=' "$COMPANION/.env"
  echo "DATA_DIR=/var/lib/inspect-companion"
  echo "CHECKLIST_FILE=/opt/inspect-companion/checklists/generic-shop-en.json"
} | "${SSH[@]}" "sudo install -m 600 -o inspect -g inspect /dev/stdin /etc/inspect-companion/.env"

if [ -f "$COMPANION/data/devices.json" ]; then
  if ! "${SSH[@]}" "sudo test -f /var/lib/inspect-companion/devices.json"; then
    echo "==> copying device token registry (hashes only)"
    "${SSH[@]}" "sudo install -m 600 -o inspect -g inspect /dev/stdin /var/lib/inspect-companion/devices.json" \
      < "$COMPANION/data/devices.json"
  fi
fi

echo "==> configuring Caddy for https://$HOST"
"${SSH[@]}" "sudo tee /etc/caddy/Caddyfile >/dev/null" <<CADDY
$HOST {
	encode gzip
	# The web console is local-only (SSH tunnel); never serve it publicly.
	@console path /console /console/*
	respond @console 404
	request_body {
		max_size 8MB
	}
	reverse_proxy 127.0.0.1:8787
}
CADDY
"${SSH[@]}" "sudo systemctl reload caddy || sudo systemctl restart caddy"

echo "==> installing dependencies and restarting the service"
"${SSH[@]}" "cd /opt/inspect-companion/companion && sudo -u inspect env UV_CACHE_DIR=/var/cache/inspect-companion/uv \
  UV_PYTHON_INSTALL_DIR=/var/cache/inspect-companion/python /usr/local/bin/uv sync --frozen --no-dev -q \
  && sudo systemctl restart inspect-companion && sleep 2 && systemctl is-active inspect-companion"

echo "==> checking https://$HOST/healthz"
for i in $(seq 1 30); do
  if out="$(curl -fsS -m 10 "https://$HOST/healthz" 2>/dev/null)"; then
    echo "$out"
    echo "Deployed: https://$HOST"
    echo "Console:  $(terraform -chdir="$HERE" output -raw console_tunnel_command)  -> http://localhost:8787/console"
    exit 0
  fi
  sleep 5
done
echo "health check failed; see: ${SSH[*]} 'journalctl -u inspect-companion -n 50; journalctl -u caddy -n 50'" >&2
exit 1
