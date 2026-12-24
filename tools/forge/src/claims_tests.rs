use super::*;

/// PF-001 is open, PF-002 in progress, PF-003 resolved.
fn some_bugs() -> BTreeMap<u32, Bug> {
    (1..)
        .zip(["open", "in-progress", "wontfix"])
        .map(|(n, status)| {
            let text = format!(
                "title = \"Bug {n}\"\nseverity = \"high\"\nstatus = \"{status}\"\n\
                 lane = \"S1 Backend\"\nwhere = \"a\"\nfound = 2026-07-21\n"
            );
            (n, toml::from_str(&text).unwrap())
        })
        .collect()
}

fn claim(facts: &str) -> Claim {
    parse(&format!("+++\n{facts}\n+++\n\nHow we know.\n")).unwrap()
}

fn some_claims() -> BTreeMap<String, Claim> {
    [
        (
            "sound",
            "claim = \"It makes sound\"\nstate = \"works\"\nchecked = 2026-08-28\ncheck = \"a b\"",
        ),
        (
            "undated",
            "claim = \"It saves\"\nstate = \"works\"\ncheck = \"c\"",
        ),
        (
            "second",
            "claim = \"Knobs jump.\"\nstate = \"broken\"\nrank = 5",
        ),
        (
            "first",
            "claim = \"It crashes\"\nstate = \"broken\"\nrank = 2\nbugs = [\"PF-001\"]",
        ),
        ("guess", "claim = \"It is fast\"\nstate = \"assumed\""),
    ]
    .map(|(name, facts)| (name.to_string(), claim(facts)))
    .into()
}

const NEXT_FILE: &str = r#"
reviewed = 2026-11-18
[[next]]
title = "One"
evidence = true
bugs = ["PF-002"]
text = "Do it."
[[next]]
title = "Two"
text = "Do it."
[[next]]
title = "Three"
text = "Do it."
[[later]]
title = "Four"
text = "Not now."
[[waiting]]
title = "Listen"
text = "Only you can."
"#;

fn today() -> Date {
    "2026-12-24".parse::<Datetime>().unwrap().date.unwrap()
}

fn next_from(text: &str) -> Next {
    toml::from_str(text).unwrap()
}

fn problems_with(name: &str, facts: &str) -> String {
    let mut claims = some_claims();
    claims.insert(name.into(), claim(facts));
    check(&claims, Some(&next_from(NEXT_FILE)), &some_bugs(), today()).join("\n")
}

fn problems_with_next(from: &str, to: &str) -> String {
    let text = NEXT_FILE.replacen(from, to, 1);
    assert_ne!(text, NEXT_FILE, "nothing to replace: {from}");
    check(
        &some_claims(),
        Some(&next_from(&text)),
        &some_bugs(),
        today(),
    )
    .join("\n")
}

#[test]
fn good_records_have_no_problems() {
    let problems = check(
        &some_claims(),
        Some(&next_from(NEXT_FILE)),
        &some_bugs(),
        today(),
    );
    assert_eq!(problems, Vec::<String>::new());
}

#[test]
fn every_rule_for_a_claim_is_enforced() {
    let long = format!("claim = \"{}\"\nstate = \"assumed\"", "x".repeat(201));
    for (facts, expected) in [
        ("claim = \" \"\nstate = \"works\"", "1 to 200 characters"),
        (long.as_str(), "1 to 200 characters, not 201"),
        (
            "claim = \"a **b** c\"\nstate = \"works\"",
            "can't contain **",
        ),
        ("claim = \"a\\nb\"\nstate = \"works\"", "a line break"),
        (
            "claim = \"a\"\nstate = \"works\"\nchecked = 2026-01-01T10:00:00",
            "checked must be a date",
        ),
        (
            "claim = \"a\"\nstate = \"assumed\"\nchecked = 2026-12-25",
            "checked is in the future",
        ),
        ("claim = \"a\"\nstate = \"works\"", "works, says who?"),
        (
            "claim = \"a\"\nstate = \"works\"\ncheck = \"b\"\nbugs = [\"PF-003\", \"PF-002\"]",
            "can't work while PF-002 is open",
        ),
        (
            "claim = \"a\"\nstate = \"works\"\ncheck = \"a `b`\"",
            "one command",
        ),
        (
            "claim = \"a\"\nstate = \"works\"\ncheck = \" \"",
            "one command",
        ),
        (
            "claim = \"a\"\nstate = \"assumed\"\nbugs = [\"PF-009\"]",
            "\"PF-009\", which is no bug",
        ),
        (
            "claim = \"a\"\nstate = \"assumed\"\nbugs = [\"PF-1\"]",
            "\"PF-1\", which is no bug",
        ),
        (
            "claim = \"a\"\nstate = \"assumed\"\nbugs = [\"PF-003\"]",
            "every bug it names is resolved",
        ),
        (
            "claim = \"a\"\nstate = \"broken\"\nrank = 9\nbugs = [\"PF-003\"]",
            "every bug it names is resolved",
        ),
        ("claim = \"a\"\nstate = \"broken\"", "needs a rank"),
        ("claim = \"a\"\nstate = \"works\"\nrank = 9", "needs a rank"),
        (
            "claim = \"a\"\nstate = \"broken\"\nrank = 5",
            "same rank as",
        ),
    ] {
        let problems = problems_with("extra", facts);
        assert!(problems.contains(expected), "{facts}\n-> {problems}");
    }
}

#[test]
fn a_claim_is_fine_while_one_of_its_bugs_is_open_or_once_it_works() {
    for facts in [
        "claim = \"a\"\nstate = \"assumed\"\nbugs = [\"PF-003\", \"PF-002\"]",
        "claim = \"a\"\nstate = \"works\"\nbugs = [\"PF-003\"]\nchecked = 2026-12-24",
    ] {
        assert_eq!(problems_with("extra", facts), "");
    }
}

#[test]
fn a_claim_needs_its_text_and_known_facts() {
    let mut claims = some_claims();
    claims.get_mut("guess").unwrap().body = "\n ".into();
    let problems = check(&claims, Some(&next_from(NEXT_FILE)), &some_bugs(), today()).join("\n");
    assert!(problems.contains("guess.md: has no text"), "{problems}");
    assert!(check(&BTreeMap::new(), None, &some_bugs(), today())[0].contains("no claims"));
    for bad in [
        "claim = \"a\"\nstate = \"probably\"",
        "claim = \"a\"\nstate = \"works\"\nsure = true",
        "state = \"works\"",
    ] {
        assert!(
            parse(&format!("+++\n{bad}\n+++\n\nText.\n")).is_err(),
            "{bad}"
        );
    }
}

#[test]
fn every_rule_for_the_next_steps_is_enforced() {
    let long = format!("text = \"{}\"", "x".repeat(701));
    for (from, to, expected) in [
        (
            "reviewed = 2026-11-18",
            "reviewed = 10:00:00",
            "reviewed must be a date",
        ),
        (
            "reviewed = 2026-11-18",
            "reviewed = 2026-12-25",
            "reviewed is in the future",
        ),
        ("[[later]]", "[[next]]", "has 4 next items, not three"),
        (
            "[[next]]\ntitle = \"Two\"",
            "[[later]]\ntitle = \"Two\"",
            "has 2 next items, not three",
        ),
        (
            "evidence = true",
            "evidence = false",
            "one of the three must be `evidence = true`",
        ),
        ("title = \"Listen\"", "title = \"\"", "1 to 200 characters"),
        (
            "title = \"Four\"",
            "title = \"**Four**\"",
            "can't contain **",
        ),
        ("text = \"Only you can.\"", "text = \"\"", "needs a text"),
        ("text = \"Only you can.\"", &long, "not 701"),
        ("Not now.", "Not\\nnow.", "one paragraph"),
        (
            "PF-002",
            "PF-009",
            "\"One\" names \"PF-009\", which is no bug",
        ),
        ("PF-002", "PF-003", "names only resolved bugs"),
    ] {
        let problems = problems_with_next(from, to);
        assert!(problems.contains(expected), "{to}\n-> {problems}");
    }
}

#[test]
fn only_plain_lower_case_names_are_records() {
    for good in ["sound", "two-words", "adr-041-step-2"] {
        assert!(is_slug(good), "{good}");
    }
    for bad in ["", "Sound", "two words", "a--b", "-a", "a_b", "a.b"] {
        assert!(!is_slug(bad), "{bad}");
    }
}

#[test]
fn the_page_reads_as_the_tools_expect() {
    let page = render(&some_claims(), Some(&next_from(NEXT_FILE)), &some_bugs());
    let expected = "\
# PluginForge — Status  (2026-11-18)

The date is when someone last read every claim and corrected what was wrong.
How to change anything here: `registry/README.md`.

## Works — and how we know

- **It makes sound.** *(checked 2026-08-28)* [Details](registry/claims/sound.md). Check: `a b`
- **It saves.** *(no check date)* [Details](registry/claims/undated.md). Check: `c`

## Broken — ranked

**1. It crashes.** *(PF-001, high, open)* [Details](registry/claims/first.md).

**2. Knobs jump.** [Details](registry/claims/second.md).

### Other open bugs

- PF-002 (high, in-progress): Bug 2.

## Assumed, never checked

- **It is fast.** [Details](registry/claims/guess.md).

## Next three things

1. *(evidence)* **One.** *(PF-002)* Do it.
2. **Two.** Do it.
3. **Three.** Do it.

## Later

- **Four.** Not now.

## Waiting on you

1. **Listen.** Only you can.
";
    assert_eq!(page.split_once('\n').unwrap().1, expected);
    assert!(page.starts_with("<!-- Generated"));
}
