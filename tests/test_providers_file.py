"""llm/providers.toml: the registry is data, so the loader must refuse data it cannot trust."""
import pytest

import providers

GOOD = {"kind": '"openai_compat"', "default_model": '"m-1"', "env_var": '"NEW_KEY"',
        "base_url": '"https://api.example.invalid/v1"', "free": "true",
        "prompt_use": '"unknown"'}


def _load(tmp_path, **changes):
    fields = {**GOOD, **changes}
    text = "[newcomer]\n" + "".join(f"{k} = {v}\n" for k, v in fields.items() if v is not None)
    path = tmp_path / "providers.toml"
    path.write_text(text)
    return providers.load_providers(path)


def test_a_new_provider_needs_only_a_table(tmp_path, monkeypatch):
    """The point of the file: from a table to a working request, with no code."""
    monkeypatch.setattr(providers, "PROVIDERS",
                        {**providers.PROVIDERS, **_load(tmp_path)})
    monkeypatch.setenv("NEW_KEY", "k")
    sent = {}

    def post(url, headers, payload, budget=None):
        sent.update(url=url, auth=headers["Authorization"], model=payload["model"])
        return {"choices": [{"message": {"content": "```faust\nprocess = _;\n```"},
                             "finish_reason": "stop"}]}

    monkeypatch.setattr(providers, "_post_with_backoff", post)
    monkeypatch.delenv("PLUGINFORGE_MODEL", raising=False)
    assert providers.resolve_provider("newcomer") == "newcomer"
    assert providers.check_credentials("newcomer") is None
    assert providers.make_generator("newcomer", system_prompt="s")("x") == "process = _;"
    assert sent == {"url": "https://api.example.invalid/v1/chat/completions",
                    "auth": "Bearer k", "model": "m-1"}


def test_an_unmeasured_limit_falls_back_to_the_smallest(tmp_path, monkeypatch):
    monkeypatch.setattr(providers, "PROVIDERS",
                        {**providers.PROVIDERS, **_load(tmp_path)})
    assert providers.request_budget("newcomer") == providers.request_budget("groq")
    known = [s.request_token_budget for s in providers.PROVIDERS.values()
             if s.request_token_budget is not None]
    assert providers.GROQ_TPM_LIMIT == min(known)


@pytest.mark.parametrize("changes,why", [
    ({"free": None}, "missing free"),
    ({"prompt_use": None}, "missing prompt_use"),
    ({"default_model": None}, "missing default_model"),
    ({"kind": None}, "missing kind"),
    ({"kind": '"grpc"'}, "kind must be"),
    ({"prompt_use": '"private"'}, "prompt_use must be"),
    ({"free": '"yes"'}, "free must be bool"),
    ({"min_max_tokens": "true"}, "min_max_tokens must be int"),
    ({"request_token_budget": "0"}, "above 0"),
    ({"request_token_buget": "8000"}, "unknown key"),
    ({"base_url": None}, "base_url"),
    ({"base_url": '"http://api.example.invalid/v1"'}, "base_url"),
    ({"base_url": '"http://localhost.example.invalid/v1"'}, "base_url"),
    ({"prompt_use": '"local"'}, "not on this machine"),
    ({"default_model": '""'}, "default_model is empty"),
    ({"env_var": None}, "needs env_var"),
    ({"kind": '"anthropic"'}, "is paid"),
    ({"request_token_budget_env": "3"}, "must be str"),
])
def test_a_table_it_cannot_trust_is_refused(tmp_path, changes, why):
    with pytest.raises(providers.ProviderFileError, match=why):
        _load(tmp_path, **changes)


def test_a_new_paid_provider_is_gated(tmp_path, monkeypatch):
    monkeypatch.setattr(providers, "PROVIDERS",
                        {**providers.PROVIDERS, **_load(tmp_path, free="false")})
    monkeypatch.delenv("PLUGINFORGE_ALLOW_PAID", raising=False)
    with pytest.raises(providers.PaidProviderError):
        providers.assert_free("newcomer")


def test_a_context_override_comes_from_the_environment(monkeypatch):
    monkeypatch.setenv("PLUGINFORGE_OLLAMA_NUM_CTX", "32768")
    assert providers.load_providers()["ollama"].request_token_budget == 32768


def test_only_ollama_claims_prompts_stay_on_the_machine():
    assert [n for n, s in providers.PROVIDERS.items() if s.prompt_use == "local"] == ["ollama"]


def test_the_shipped_file_says_what_each_vendor_does_with_prompts():
    """The privacy rule reads this, so a change here should be deliberate."""
    assert {name: spec.prompt_use for name, spec in providers.PROVIDERS.items()} == {
        "gemini": "may_train", "groq": "unknown", "openrouter": "unknown",
        "ollama": "local", "anthropic": "unknown"}


def test_a_spec_built_in_code_is_paid_unless_it_says_otherwise():
    assert providers.ProviderSpec(name="x", kind="gemini", default_model="m").free is False
