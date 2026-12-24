use super::*;
use std::path::PathBuf;

const GOOD: &str = r#"
title = "Knobs jump"
severity = "high"
status = "fixed"
lane = "S1 Backend"
where = "`ParamPool.cpp:75`"
found = 2026-07-21
closed = 2026-07-22
closed_by = ["efbb5a5"]
"#;

/// A throwaway repository with one good record, PF-001.
struct Repo(PathBuf);

impl Repo {
    fn new(name: &str) -> Self {
        let root = std::env::temp_dir().join(format!("forge-{}-{name}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(root.join(DIR)).unwrap();
        std::fs::create_dir_all(root.join("tests")).unwrap();
        std::fs::write(root.join("tests/test_a.py"), "def test_it(): ...").unwrap();
        std::fs::write(root.join("notes.md"), "not a test").unwrap();
        let repo = Repo(root);
        repo.write("PF-001.toml", GOOD);
        repo
    }
    fn write(&self, name: &str, text: &str) {
        std::fs::write(self.0.join(DIR).join(name), text).unwrap();
    }
    fn problems(&self) -> Vec<String> {
        let mut loaded = load(&self.0);
        loaded.problems.extend(check(&self.0, &loaded.bugs));
        loaded.problems
    }
}

impl Drop for Repo {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

#[test]
fn a_good_record_has_no_problems() {
    assert_eq!(Repo::new("good").problems(), Vec::<String>::new());
}

#[test]
fn each_kind_of_bad_record_is_named() {
    let long = format!("title = \"{}\"", "x".repeat(MAX_TITLE + 1));
    let cases: &[(&str, &str, &str)] = &[
        // (text in GOOD, what replaces it, the complaint)
        (
            "severity = \"high\"",
            "severity = \"huge\"",
            "unknown variant `huge`",
        ),
        (
            "status = \"fixed\"",
            "status = \"done\"",
            "unknown variant `done`",
        ),
        (
            "lane = \"S1 Backend\"",
            "lane = \"S9\"",
            "unknown variant `S9`",
        ),
        ("severity = \"high\"", "", "missing field `severity`"),
        (
            "severity = \"high\"",
            "severity = \"high\"\nowner = \"me\"",
            "unknown field `owner`",
        ),
        ("found = 2026-07-21", "found = \"July\"", "invalid type"),
        (
            "found = 2026-07-21",
            "found = 2026-07-21T10:00:00Z",
            "found must be a date",
        ),
        (
            "closed = 2026-07-22",
            "closed = 2026-07-20",
            "closed is earlier than found",
        ),
        ("title = \"Knobs jump\"", "title = \" \"", "title must be"),
        ("title = \"Knobs jump\"", &long, "title must be"),
        (
            "title = \"Knobs jump\"",
            "title = \"a | b\"",
            "title can't contain |",
        ),
        (
            "title = \"Knobs jump\"",
            "title = \"like PF-404\"",
            "mentions PF-404",
        ),
        ("status = \"fixed\"", "status = \"open\"", "is not closed"),
        ("closed_by = [\"efbb5a5\"]", "", "needs closed_by"),
        (
            "closed_by = [\"efbb5a5\"]",
            "closed_by = [\"this session\"]",
            "must be a commit or test",
        ),
        (
            "closed_by = [\"efbb5a5\"]",
            "closed_by = [\"unrecorded\"]",
            "only for old bugs",
        ),
        (
            "closed_by = [\"efbb5a5\"]",
            "closed_by = [\"test:tests/gone.py::t\"]",
            "does not exist",
        ),
        (
            "closed_by = [\"efbb5a5\"]",
            "closed_by = [\"test:../tests/test_a.py\"]",
            "outside a tests/ folder",
        ),
        (
            "closed_by = [\"efbb5a5\"]",
            "closed_by = [\"test:notes.md\"]",
            "outside a tests/ folder",
        ),
        (
            "closed_by = [\"efbb5a5\"]",
            "closed_by = [\"test:tests/test_a.py::test_gone\"]",
            "does not have",
        ),
        (
            "closed_by = [\"efbb5a5\"]",
            "closed_by = [\"test:tests/test_a.py::\"]",
            "does not have",
        ),
        (
            "closed_by = [\"efbb5a5\"]",
            "closed_by = [\"test:tests/test_a.py|x\"]",
            "closed_by can't contain |",
        ),
        (
            "closed_by = [\"efbb5a5\"]",
            "closed_by = [\"efbb5a\"]",
            "must be a commit or test",
        ),
        (
            "closed_by = [\"efbb5a5\"]",
            "closed_by = [\"efbb5ag\"]",
            "must be a commit or test",
        ),
        (
            "title = \"Knobs jump\"",
            "title = \"two\\nlines\"",
            "title can't contain |",
        ),
        ("`ParamPool.cpp:75`", "a | b", "where can't contain |"),
        ("`ParamPool.cpp:75`", " ", "where is empty"),
        (
            "status = \"fixed\"",
            "status = \"fixed\"\nnote = \"a | b\"",
            "note can't contain |",
        ),
        (
            "closed = 2026-07-22",
            "closed = 2026-07-22T10:00:00Z",
            "closed must be a date",
        ),
        (
            "status = \"fixed\"\nlane = \"S1 Backend\"\nwhere = \"`ParamPool.cpp:75`\"\nfound = 2026-07-21\nclosed = 2026-07-22",
            "status = \"open\"\nlane = \"S1 Backend\"\nwhere = \"x\"\nfound = 2026-07-21",
            "is not closed",
        ),
        (
            "status = \"fixed\"\nlane = \"S1 Backend\"\nwhere = \"`ParamPool.cpp:75`\"\nfound = 2026-07-21\nclosed = 2026-07-22\nclosed_by = [\"efbb5a5\"]",
            "status = \"open\"\nlane = \"S1 Backend\"\nwhere = \"x\"\nfound = 2026-07-21\nclosed = 2026-07-22",
            "is not closed",
        ),
        (
            "closed_by = [\"efbb5a5\"]",
            "closed_by = [\"efbb5a5\"]\ndetail = [\"notes.txt\"]",
            "detail file does not exist",
        ),
        (
            "closed_by = [\"efbb5a5\"]",
            "closed_by = [\"efbb5a5\"]\ndetail = [\"../../notes.md\"]",
            "detail file does not exist",
        ),
        (
            "closed_by = [\"efbb5a5\"]",
            "detail = [\"PF-001.md\"]\nclosed_by = [\"efbb5a5\"]",
            "detail file does not exist",
        ),
        ("status = \"fixed\"\n", "status = \"wontfix\"\n", ""),
    ];
    for (i, (from, to, complaint)) in cases.iter().enumerate() {
        let repo = Repo::new(&format!("bad{i}"));
        assert!(GOOD.contains(from), "case {i}");
        repo.write("PF-001.toml", &GOOD.replace(from, to));
        let problems = repo.problems();
        if complaint.is_empty() {
            assert_eq!(problems, Vec::<String>::new(), "case {i}");
        } else {
            assert!(
                problems
                    .iter()
                    .any(|p| p.contains("PF-001.toml") && p.contains(complaint)),
                "case {i}: {problems:?}"
            );
        }
    }
}

#[test]
fn a_test_can_close_a_bug() {
    let repo = Repo::new("test-evidence");
    repo.write(
        "PF-001.toml",
        &GOOD.replace("efbb5a5", "test:tests/test_a.py::test_it"),
    );
    assert_eq!(repo.problems(), Vec::<String>::new());
}

#[test]
fn wontfix_needs_a_reason() {
    let repo = Repo::new("wontfix");
    let text = GOOD
        .replace("\"fixed\"", "\"wontfix\"")
        .replace("closed_by = [\"efbb5a5\"]", "");
    repo.write("PF-001.toml", &text);
    assert!(repo.problems()[0].contains("says why"));
}

#[test]
fn files_that_are_not_records_are_named() {
    let repo = Repo::new("names");
    repo.write("PF-1.toml", GOOD);
    repo.write("PF-000.toml", GOOD);
    repo.write("PF-4294967295.toml", GOOD);
    repo.write("notes.txt", "");
    repo.write("PF-001.md", "a story nobody links to");
    let all = repo.problems().join("\n");
    assert!(all.contains("PF-1.toml: expected"), "{all}");
    assert!(all.contains("PF-000.toml: expected"), "{all}");
    assert!(all.contains("PF-4294967295.toml: expected"), "{all}");
    assert!(all.contains("notes.txt: expected"), "{all}");
    assert!(all.contains("PF-001.md: no bug lists it"), "{all}");
}

#[test]
fn a_deleted_record_is_noticed() {
    let repo = Repo::new("gap");
    repo.write("PF-003.toml", GOOD);
    assert!(repo.problems()[0].contains("PF-002.toml: missing"));
}

#[test]
fn the_skipped_number_stays_unused() {
    let repo = Repo::new("skipped");
    for n in (2..=89).filter(|n| *n != 88) {
        repo.write(&format!("PF-{n:03}.toml"), GOOD);
    }
    assert_eq!(repo.problems(), Vec::<String>::new());
    repo.write("PF-088.toml", GOOD);
    assert!(repo.problems()[0].contains("stays unused"));
}

#[test]
fn an_old_bug_may_say_unrecorded() {
    let repo = Repo::new("unrecorded");
    for n in 2..=7 {
        repo.write(&format!("PF-{n:03}.toml"), GOOD);
    }
    repo.write("PF-007.toml", &GOOD.replace("efbb5a5", "unrecorded"));
    assert_eq!(repo.problems(), Vec::<String>::new());
}

#[test]
fn a_detail_file_must_be_a_real_file_with_text() {
    let repo = Repo::new("detail");
    repo.write("PF-001.toml", &format!("{GOOD}detail = [\"PF-001.md\"]\n"));
    repo.write("PF-001.md", "the story");
    assert_eq!(repo.problems(), Vec::<String>::new());
    repo.write("PF-001.md", "");
    assert!(repo.problems()[0].contains("is empty"));
    #[cfg(unix)]
    {
        let link = repo.0.join(DIR).join("PF-001.md");
        std::fs::remove_file(&link).unwrap();
        std::os::unix::fs::symlink(repo.0.join("notes.md"), &link).unwrap();
        assert!(repo.problems()[0].contains("does not exist"));
    }
}

#[test]
fn an_empty_or_missing_registry_is_not_a_pass() {
    let repo = Repo::new("empty");
    std::fs::remove_file(repo.0.join(DIR).join("PF-001.toml")).unwrap();
    assert!(!repo.problems().is_empty());
    std::fs::remove_dir_all(repo.0.join(DIR)).unwrap();
    assert!(!repo.problems().is_empty());
}

#[test]
fn the_page_lists_open_bugs_first() {
    let repo = Repo::new("page");
    repo.write(
        "PF-002.toml",
        &GOOD
            .replace("\"fixed\"", "\"open\"")
            .replace("closed = 2026-07-22", "note = \"seen twice\"")
            .replace("closed_by = [\"efbb5a5\"]", ""),
    );
    let page = render(&load(&repo.0).bugs);
    let open = "| PF-002 | Knobs jump | high | open | S1 Backend | `ParamPool.cpp:75` | 2026-07-21 | seen twice |  |";
    let done = "| PF-001 | Knobs jump | high | fixed | S1 Backend | `ParamPool.cpp:75` | 2026-07-21 | `efbb5a5` (2026-07-22) |  |";
    assert!(
        page.find(open).unwrap() < page.find(done).unwrap(),
        "{page}"
    );
}
