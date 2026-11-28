# Lightsail instance for the inspection companion.
# Secrets are NOT passed here: user_data only installs packages and the SSH
# public key; deploy.sh copies .env over SSH, so Terraform state holds no secrets.

resource "aws_lightsail_instance" "companion" {
  name              = var.name
  availability_zone = "${var.region}${var.availability_zone_suffix}"
  blueprint_id      = var.blueprint_id
  bundle_id         = var.bundle_id
  user_data = templatefile("${path.module}/cloud-init.sh.tftpl", {
    ssh_public_key = trimspace(file(pathexpand(var.ssh_public_key_path)))
  })
}

resource "aws_lightsail_static_ip" "companion" {
  name = "${var.name}-ip"
}

resource "aws_lightsail_static_ip_attachment" "companion" {
  static_ip_name = aws_lightsail_static_ip.companion.name
  instance_name  = aws_lightsail_instance.companion.name

  # The instance name stays the same when it is replaced (e.g. new user_data),
  # so re-attach explicitly; otherwise the IP silently stays detached.
  lifecycle {
    replace_triggered_by = [aws_lightsail_instance.companion]
  }
}

# Only SSH (from your IP) and HTTP/HTTPS (Caddy + Let's Encrypt) are public.
# The companion itself listens on 127.0.0.1:8787 and is never exposed directly.
resource "aws_lightsail_instance_public_ports" "companion" {
  instance_name = aws_lightsail_instance.companion.name

  # A replaced instance starts with Lightsail's default ports; re-apply ours.
  lifecycle {
    replace_triggered_by = [aws_lightsail_instance.companion]
  }

  port_info {
    protocol  = "tcp"
    from_port = 22
    to_port   = 22
    cidrs     = [var.ssh_cidr]
  }

  port_info {
    protocol  = "tcp"
    from_port = 80
    to_port   = 80
    cidrs     = ["0.0.0.0/0"]
  }

  port_info {
    protocol  = "tcp"
    from_port = 443
    to_port   = 443
    cidrs     = ["0.0.0.0/0"]
  }
}
