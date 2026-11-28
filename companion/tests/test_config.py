from inspect_companion.config import Settings


def test_empty_agent_config_file_is_unset(tmp_path):
    env = tmp_path / ".env"
    env.write_text("AGENT_CONFIG_FILE=\nAGORA_APP_ID=x\n")
    s = Settings(_env_file=env)
    assert s.agent_config_file is None and s.agora_app_id == "x"


def test_report_effort_is_validated(tmp_path):
    import pytest
    from pydantic import ValidationError
    env = tmp_path / ".env"
    env.write_text("REPORT_EFFORT=xhigh\n")
    assert Settings(_env_file=env).report_effort == "xhigh"
    env.write_text("REPORT_EFFORT=extreme\n")
    with pytest.raises(ValidationError):
        Settings(_env_file=env)
