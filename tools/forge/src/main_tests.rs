use super::*;

const GOOD: &str = "title = \"Knobs jump\"\nseverity = \"high\"\nstatus = \"open\"\n\
    lane = \"S1 Backend\"\nwhere = \"`a.cpp:1`\"\nfound = 2026-07-21\n";

/// A throwaway repository with PF-001 and PF-002.
fn repo(name: &str) -> PathBuf {
    let root = std::env::temp_dir().join(format!("forge-main-{}-{name}", std::process::id()));
    let _ = std::fs::remove_dir_all(&root);
    std::fs::create_dir_all(root.join(bugs::DIR)).unwrap();
    std::fs::create_dir_all(root.join("docs")).unwrap();
    for file in ["PF-001.toml", "PF-002.toml"] {
        std::fs::write(root.join(bugs::DIR).join(file), GOOD).unwrap();
    }
    root
}

#[test]
fn check_wants_the_page_that_render_writes() {
    let root = repo("fresh");
    assert!(run(&root, &Command::Check).1[0].contains("out of date"));
    assert_eq!(run(&root, &Command::Render), (2, vec![]));
    assert_eq!(run(&root, &Command::Check), (2, vec![]));

    let page = root.join(bugs::PAGE);
    let text = std::fs::read_to_string(&page).unwrap();
    std::fs::write(&page, text.replace("Knobs jump", "Knobs hop")).unwrap();
    assert!(run(&root, &Command::Check).1[0].contains("edited by hand"));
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
fn deleting_the_newest_record_is_noticed() {
    let root = repo("newest");
    run(&root, &Command::Render);
    std::fs::remove_file(root.join(bugs::DIR).join("PF-002.toml")).unwrap();
    for command in [Command::Render, Command::Check] {
        let problems = run(&root, &command).1.join("\n");
        assert!(problems.contains("PF-002.toml: missing"), "{problems}");
    }
    std::fs::remove_dir_all(root).unwrap();
}
