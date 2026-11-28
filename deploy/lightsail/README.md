# Companion on AWS Lightsail

Terraform for one Lightsail instance running the inspection companion behind
Caddy (automatic Let's Encrypt HTTPS on a free `sslip.io` hostname).

```
Board ──HTTPS──► Caddy :443 ──► 127.0.0.1:8787 companion (systemd, uv)
You   ──ssh -L 8787──► 127.0.0.1:8787/console        Agora / Anthropic ◄── outbound
```

- Region `ap-southeast-1`, bundle `micro_3_0` (2 vCPU, 1 GB, ~$7/month), Ubuntu 24.04.
- Public ports: 80/443 (Caddy) and 22 from `ssh_cidr` only. The app listens on
  127.0.0.1; `/console` is never served publicly (Caddy 404 + app loopback check).
- Secrets never pass through Terraform: `deploy.sh` copies `companion/.env`
  (mode 600, user `inspect`) and the device token registry over SSH.
- State is local and git-ignored (`terraform.tfstate*`, `*.tfvars`, `tfplan`).

## Create

```sh
cd projects/inspector/deploy/lightsail
echo "ssh_cidr = \"$(curl -s https://checkip.amazonaws.com)/32\"" > terraform.tfvars
terraform init
terraform plan -out tfplan && terraform apply tfplan
./deploy.sh            # code + .env + Caddy + service; ends with a /healthz check
terraform output base_url
```

Point the board at `base_url`: Vibe Mode shared key `insp_url` (plus `insp_token`),
or `CONFIG_APP_CONFIG_DEV_COMPANION_URL` in the git-ignored `sdkconfig.local.defaults`,
then `python mosaico.py iris system-update --project projects/inspector`.

## Update, operate, remove

- Code or `.env` changed: `./deploy.sh` (idempotent).
- Console: `terraform output -raw console_tunnel_command`, then open http://localhost:8787/console.
- Logs: `ssh ubuntu@<ip> 'journalctl -u inspect-companion -f'` (Caddy: `-u caddy`).
- Data: `/var/lib/inspect-companion` (sessions, devices.json). Back up with
  `rsync -a ubuntu@<ip>:/var/lib/inspect-companion/ ./backup/` (sudo needed) or a Lightsail snapshot.
- Your IP changed: update `ssh_cidr` and `terraform apply`.
- Remove everything: `terraform destroy` (instance + static IP; data is lost).

Notes: Lightsail runs the launch script with `/bin/sh`, so `cloud-init.sh.tftpl`
must stay POSIX. Changing it replaces the instance; the static IP and port rules
are re-attached automatically (`replace_triggered_by`), and the next `./deploy.sh`
restores the app (data on the old instance is lost: back it up first).
