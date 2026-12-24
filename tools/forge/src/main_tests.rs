use super::*;

const GOOD: &str = "title = \"Knobs jump\"\nseverity = \"high\"\nstatus = \"open\"\n\
    lane = \"S1 Backend\"\nwhere = \"`a.cpp:1`\"\nfound = 2026-07-21\n";

const DECISION: &str =
    "+++\ntitle = \"Use Faust\"\nstatus = \"accepted\"\ndate = 2026-04-28\n+++\n\nWhy.\n";

const CLAIM: &str =
    "+++\nclaim = \"It makes sound\"\nstate = \"works\"\nchecked = 2026-01-02\n+++\n\nHeard it.\n";

const NEXT: &str = "reviewed = 2026-11-18\n\
    [[next]]\ntitle = \"One\"\ntext = \"Do it.\"\nevidence = true\n\
    [[next]]\ntitle = \"Two\"\ntext = \"Do it.\"\n\
    [[next]]\ntitle = \"Three\"\ntext = \"Do it.\"\n";

/// A throwaway repository with PF-001, PF-002, ADR-001, ADR-002 and one claim.
fn repo(name: &str) -> PathBuf {
    let root = std::env::temp_dir().join(format!("forge-main-{}-{name}", std::process::id()));
    let _ = std::fs::remove_dir_all(&root);
    std::fs::create_dir_all(root.join(bugs::DIR)).unwrap();
    std::fs::create_dir_all(root.join("docs")).unwrap();
    for file in ["PF-001.toml", "PF-002.toml"] {
        std::fs::write(root.join(bugs::DIR).join(file), GOOD).unwrap();
    }
    std::fs::create_dir_all(root.join(adr::DIR)).unwrap();
    for file in ["ADR-001.md", "ADR-002.md"] {
        std::fs::write(root.join(adr::DIR).join(file), DECISION).unwrap();
    }
    std::fs::create_dir_all(root.join(claims::DIR)).unwrap();
    std::fs::write(root.join(claims::DIR).join("sound.md"), CLAIM).unwrap();
    std::fs::write(root.join(claims::NEXT), NEXT).unwrap();
    root
}

#[test]
fn check_wants_the_page_that_render_writes() {
    let root = repo("fresh");
    assert!(run(&root, &Command::Check).1[0].contains("out of date"));
    assert_eq!(run(&root, &Command::Render), ((2, 2, 1), vec![]));
    assert_eq!(run(&root, &Command::Check), ((2, 2, 1), vec![]));

    for (page, from) in [
        (bugs::PAGE, "Knobs jump"),
        (adr::PAGE, "Use Faust"),
        (claims::PAGE, "It makes sound"),
    ] {
        let path = root.join(page);
        let text = std::fs::read_to_string(&path).unwrap();
        std::fs::write(&path, text.replace(from, "changed")).unwrap();
        let problems = run(&root, &Command::Check).1;
        assert_eq!(problems.len(), 1, "{problems:?}");
        assert!(problems[0].starts_with(page) && problems[0].contains("edited by hand"));
        std::fs::write(&path, text).unwrap();
    }
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn render_refuses_bad_records_and_leaves_the_page_alone() {
    let root = repo("refuse");
    run(&root, &Command::Render);
    let before = std::fs::read_to_string(root.join(bugs::PAGE)).unwrap();
    for bad in [
        "not toml".to_string(),
        GOOD.replace("Knobs jump", ""),
        GOOD.replace("high", "huge"),
    ] {
        std::fs::write(root.join(bugs::DIR).join("PF-001.toml"), bad).unwrap();
        assert!(!run(&root, &Command::Render).1.is_empty());
        assert!(!run(&root, &Command::Check).1.is_empty());
        let after = std::fs::read_to_string(root.join(bugs::PAGE)).unwrap();
        assert_eq!(before, after);
    }
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn a_bad_decision_stops_both_commands() {
    let root = repo("decision");
    run(&root, &Command::Render);
    let before = std::fs::read_to_string(root.join(adr::PAGE)).unwrap();
    for bad in ["no facts".to_string(), DECISION.replace("Use Faust", "")] {
        std::fs::write(root.join(adr::DIR).join("ADR-001.md"), bad).unwrap();
        assert!(!run(&root, &Command::Render).1.is_empty());
        let after = std::fs::read_to_string(root.join(adr::PAGE)).unwrap();
        assert_eq!(before, after);
    }
    std::fs::write(root.join(adr::DIR).join("ADR-001.md"), DECISION).unwrap();
    assert_eq!(run(&root, &Command::Check).1, Vec::<String>::new());
    std::fs::write(root.join(adr::DIR).join("ADR-1.md"), DECISION).unwrap();
    assert!(run(&root, &Command::Check).1[0].contains("ADR-1.md: expected"));
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn deleting_the_newest_record_is_noticed() {
    let root = repo("newest");
    run(&root, &Command::Render);
    std::fs::remove_file(root.join(bugs::DIR).join("PF-002.toml")).unwrap();
    std::fs::remove_file(root.join(adr::DIR).join("ADR-002.md")).unwrap();
    for command in [Command::Render, Command::Check] {
        let problems = run(&root, &command).1.join("\n");
        assert!(problems.contains("PF-002.toml: missing"), "{problems}");
        assert!(problems.contains("ADR-002.md: missing"), "{problems}");
    }
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn a_bad_claim_or_next_step_stops_both_commands() {
    let root = repo("claim");
    run(&root, &Command::Render);
    let before = std::fs::read_to_string(root.join(claims::PAGE)).unwrap();
    let claim = format!("{}/sound.md", claims::DIR);
    for (file, good, bad) in [
        (claim.as_str(), CLAIM, CLAIM.replace("works", "perhaps")),
        (claim.as_str(), CLAIM, CLAIM.replace("Heard it.", "")),
        (claims::NEXT, NEXT, NEXT.replace("evidence = true", "")),
        (claims::NEXT, NEXT, "not toml".to_string()),
    ] {
        std::fs::write(root.join(file), bad).unwrap();
        assert!(!run(&root, &Command::Render).1.is_empty());
        assert!(!run(&root, &Command::Check).1.is_empty());
        let after = std::fs::read_to_string(root.join(claims::PAGE)).unwrap();
        assert_eq!(before, after);
        std::fs::write(root.join(file), good).unwrap();
    }
    std::fs::write(root.join(claims::DIR).join("Sound.md"), CLAIM).unwrap();
    assert!(run(&root, &Command::Check).1[0].contains("Sound.md: expected"));
    std::fs::remove_file(root.join(claims::DIR).join("Sound.md")).unwrap();
    std::fs::remove_file(root.join(claims::NEXT)).unwrap();
    assert!(run(&root, &Command::Check).1[0].starts_with(claims::NEXT));
    std::fs::remove_dir_all(root).unwrap();
}
