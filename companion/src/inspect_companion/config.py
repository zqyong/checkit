"""Settings from environment / .env. Secrets are never logged or returned by the API."""
from __future__ import annotations

from functools import lru_cache
from pathlib import Path
from typing import Literal

from pydantic import SecretStr, field_validator
from pydantic_settings import BaseSettings, SettingsConfigDict


class Settings(BaseSettings):
    model_config = SettingsConfigDict(env_file=".env", env_file_encoding="utf-8", extra="ignore")

    agora_app_id: str = ""
    agora_app_cert: SecretStr = SecretStr("")
    agora_customer_id: str = ""
    agora_customer_secret: SecretStr = SecretStr("")
    agora_whip_base_url: str = "https://ap-webrtc-whip.ap.sd-rtn.com"
    agora_rest_base_url: str = "https://api.agora.io/api/conversational-ai-agent/v2"
    agent_config_file: Path | None = None
    checklist_file: Path = Path("../checklists/generic-shop-en.json")
    data_dir: Path = Path("./data")
    anthropic_api_key: SecretStr = SecretStr("")   # empty: the SDK's own credential lookup
    anthropic_model: str = "claude-opus-5-5"
    # Claude effort for reports: more thinking = slower, more tokens, usually more careful.
    report_effort: Literal["low", "medium", "high", "xhigh", "max"] = "high"
    # IANA zone for times shown in reports and the console (the server runs on UTC).
    report_timezone: str = "UTC"

    @field_validator("report_timezone")
    @classmethod
    def _valid_zone(cls, value: str) -> str:
        from zoneinfo import ZoneInfo
        ZoneInfo(value)   # raises for unknown zones
        return value
    report_max_photo_px: int = 1024        # long side of photos sent to the model

    # Session tuning
    whip_token_ttl_s: int = 1800
    agent_token_ttl_s: int = 3600
    agent_idle_timeout_s: int = 120
    history_poll_s: float = 15.0
    retry_scale: float = 1.0   # tests shrink retry delays

    @field_validator("agent_config_file", mode="before")
    @classmethod
    def _empty_path_is_none(cls, value):
        # `AGENT_CONFIG_FILE=` in .env means "not set", not the current directory.
        return None if value is None or str(value).strip() == "" else value

    def missing_agora(self) -> list[str]:
        missing = []
        if not self.agora_app_id:
            missing.append("AGORA_APP_ID")
        if not self.agora_app_cert.get_secret_value():
            missing.append("AGORA_APP_CERT")
        if not self.agora_customer_id:
            missing.append("AGORA_CUSTOMER_ID")
        if not self.agora_customer_secret.get_secret_value():
            missing.append("AGORA_CUSTOMER_SECRET")
        return missing


@lru_cache
def get_settings() -> Settings:
    return Settings()
