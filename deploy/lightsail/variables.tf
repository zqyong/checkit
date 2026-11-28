variable "region" {
  description = "AWS region for the Lightsail instance."
  type        = string
  default     = "ap-southeast-1"
}

variable "name" {
  description = "Name of the Lightsail instance and static IP."
  type        = string
  default     = "inspect-companion"
}

variable "availability_zone_suffix" {
  description = "Availability zone letter within the region."
  type        = string
  default     = "a"
}

variable "bundle_id" {
  description = "Lightsail bundle (micro_3_0 = 2 vCPU, 1 GB RAM, 40 GB SSD, IPv4)."
  type        = string
  default     = "micro_3_0"
}

variable "blueprint_id" {
  description = "Lightsail OS blueprint."
  type        = string
  default     = "ubuntu_24_04"
}

variable "ssh_public_key_path" {
  description = "Public key installed for the ubuntu user (private key stays on your machine)."
  type        = string
  default     = "~/.ssh/id_ed25519.pub"
}

variable "ssh_cidr" {
  description = "CIDR allowed to reach SSH (port 22), e.g. your public IP /32."
  type        = string
  validation {
    condition     = can(cidrhost(var.ssh_cidr, 0))
    error_message = "ssh_cidr must be a CIDR such as 203.0.113.7/32."
  }
}
