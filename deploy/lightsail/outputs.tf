locals {
  ip       = aws_lightsail_static_ip.companion.ip_address
  hostname = "${replace(local.ip, ".", "-")}.sslip.io"
}

output "static_ip" {
  value = local.ip
}

output "hostname" {
  description = "Public HTTPS hostname (sslip.io resolves it to the static IP)."
  value       = local.hostname
}

output "base_url" {
  description = "Companion URL for the board (insp_url / developer fallback)."
  value       = "https://${local.hostname}"
}

output "ssh_command" {
  value = "ssh ubuntu@${local.ip}"
}

output "console_tunnel_command" {
  description = "Then open http://localhost:8787/console"
  value       = "ssh -N -L 8787:127.0.0.1:8787 ubuntu@${local.ip}"
}
