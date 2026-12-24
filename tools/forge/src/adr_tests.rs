use super::*;
use std::path::PathBuf;

const GOOD: &str = "+++\ntitle = \"Use Faust\"\nstatus = \"accepted\"\ndate = 2026-04-28\n\
    decided = 2026-05-01\nnote = \"see ADR-002\"\n\n\
    [[amendment]]\ndate = 2026-06-01\ntitle = \"Only 2.x\"\n+++\n\n**Context:** why.\n\nAmended 2026-06-01.\n";

/// A throwaway repository with ADR-001 and ADR-002.
struct Repo(PathBuf);

impl Repo {
    fn new(name: &str) -> Self {
        let root = std::env::temp_dir().join(format!("forge-adr-{}-{name}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(root.join(DIR)).unwrap();
        let repo = Repo(root);
        repo.write("ADR-001.md", GOOD);
        repo.write("ADR-002.md", GOOD);
        repo
    }
    fn write(&self, name: &str, text: &str) {
        std::fs::write(self.0.join(DIR).join(name), text).unwrap();
    }
    fn problems(&self) -> String {
        let mut loaded = load(&self.0);
        loaded.problems.extend(check(&loaded.adrs));
        loaded.problems.join("\n")
    }
}

impl Drop for Repo {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

#[test]
fn good_records_have_no_problems() {
    let repo = Repo::new("good");
    assert_eq!(repo.problems(), "");
    repo.write(
        "ADR-001.md",
        &GOOD.replace(
            "\"accepted\"",
            "\"superseded\"\nsuperseded_by = [\"ADR-002\"]",
        ),
    );
    assert_eq!(repo.problems(), "");
}

#[test]
fn each_kind_of_bad_record_is_named() {
    let long = format!("title = \"{}\"", "x".repeat(MAX_TITLE + 1));
    let cases: &[(&str, &str, &str)] = &[
        // (text in GOOD, what replaces it, the complaint)
        (
            "+++\ntitle",
            "# Use Faust\n+++\ntitle",
            "between two +++ lines",
        ),
        (
            "\n+++\n\n**Context",
            "\n\n**Context",
            "between two +++ lines",
        ),
        ("\"accepted\"", "\"under evaluation\"", "unknown variant"),
        ("status = \"accepted\"\n", "", "missing field `status`"),
        (
            "date = 2026-04-28",
            "owner = \"me\"\ndate = 2026-04-28",
            "unknown field `owner`",
        ),
        ("title = \"Only 2.x\"", "why = \"x\"", "unknown field `why`"),
        (
            "title = \"Use Faust\"",
            "title = \" \"",
            "1 to 200 characters",
        ),
        (
            "title = \"Use Faust\"",
            &long,
            "1 to 200 characters, not 201",
        ),
        ("\"Use Faust\"", "\"Use | Faust\"", "title can't contain |"),
        ("\"Only 2.x\"", "\"Only | 2.x\"", "title can't contain |"),
        ("\"Only 2.x\"", "\"\"", "1 to 200 characters"),
        ("\"see ADR-002\"", "\"a | b\"", "note can't contain |"),
        ("see ADR-002", "see ADR-777", "mentions ADR-777"),
        ("Use Faust", "Use ADR-777", "mentions ADR-777"),
        ("2026-04-28", "2026-04-28T10:00:00Z", "date must be a date"),
        ("2026-05-01", "2026-05-01T10:00:00Z", "must be dates"),
        ("2026-06-01", "2026-06-01T10:00:00Z", "must be dates"),
        ("2026-05-01", "2026-04-01", "2026-04-01 is earlier"),
        ("2026-06-01", "2026-04-01", "2026-04-01 is earlier"),
        ("\"accepted\"", "\"proposed\"", "can't have a decided date"),
        ("\"accepted\"", "\"superseded\"", "go together"),
        ("note", "superseded_by = [\"ADR-002\"]\nnote", "go together"),
        (
            "\"accepted\"",
            "\"superseded\"\nsuperseded_by = [\"ADR-777\"]",
            "names \"ADR-777\"",
        ),
        (
            "\"accepted\"",
            "\"superseded\"\nsuperseded_by = [\"ADR-001\"]",
            "names \"ADR-001\"",
        ),
        (
            "title = \"Only 2.x\"",
            "title = \"Only 2.x\"\nstatus = \"superseded\"",
            "an amendment can't be superseded",
        ),
        (
            "**Context:** why.\n\nAmended 2026-06-01.",
            "",
            "no reasoning",
        ),
        ("Amended 2026-06-01", "Amended", "amendment of 2026-06-01"),
        ("Only 2.x", "See ADR-777", "mentions ADR-777"),
        ("\"Use Faust\"", "\"Use\\nFaust\"", "title can't contain"),
        ("\"Only 2.x\"", "\"Only\\r2.x\"", "title can't contain"),
        ("\"see ADR-002\"", "\"a\\nb\"", "note can't contain"),
        ("\"see ADR-002\"", "\"a\\rb\"", "note can't contain"),
        (
            "**Context:**",
            "**Status:** Proposed\n",
            "states its status again",
        ),
        (
            "**Context:**",
            "| Status | Proposed |\n",
            "states its status again",
        ),
        (
            "**Context:**",
            "- *Status*: Proposed\n",
            "states its status again",
        ),
        (
            "**Context:**",
            "Status: Proposed\n",
            "states its status again",
        ),
        (
            "**Context:**",
            "| **Status** | Proposed |\n",
            "states its status again",
        ),
    ];
    let repo = Repo::new("bad");
    for (from, to, complaint) in cases {
        assert!(GOOD.contains(from), "{from}");
        repo.write("ADR-001.md", &GOOD.replacen(from, to, 1));
        let problems = repo.problems();
        assert!(
            problems.contains(complaint) && problems.contains("ADR-001.md"),
            "{to:?} gave {problems:?}, expected {complaint:?}"
        );
    }
}

#[test]
fn a_missing_or_misnamed_record_is_noticed() {
    let repo = Repo::new("names");
    repo.write("ADR-004.md", GOOD);
    assert!(repo.problems().contains("ADR-003.md: missing"));
    repo.write("ADR-003.md", GOOD);
    assert_eq!(repo.problems(), "");
    repo.write("ADR-03.md", GOOD);
    repo.write("notes.txt", "");
    let problems = repo.problems();
    assert!(problems.contains("ADR-03.md: expected"), "{problems}");
    assert!(problems.contains("notes.txt: expected"), "{problems}");
}

#[test]
fn an_unused_number_must_leave_the_list_before_it_is_used() {
    let repo = Repo::new("unused");
    for n in 3..=10 {
        repo.write(&format!("ADR-{n:03}.md"), GOOD);
    }
    assert!(repo
        .problems()
        .contains("ADR-010.md: this number is on the unused list"));
}

#[test]
fn an_empty_or_absent_folder_is_a_problem() {
    let repo = Repo::new("empty");
    std::fs::remove_dir_all(repo.0.join(DIR)).unwrap();
    assert!(repo.problems().contains("no decision records"));
}

#[test]
fn the_page_groups_by_status_and_shows_what_waits() {
    let repo = Repo::new("page");
    repo.write(
        "ADR-001.md",
        &GOOD.replace(
            "\"accepted\"",
            "\"superseded\"\nsuperseded_by = [\"ADR-002\"]",
        ),
    );
    repo.write(
        "ADR-002.md",
        &GOOD.replace("\"Only 2.x\"", "\"Only 2.x\"\nstatus = \"proposed\""),
    );
    repo.write(
        "ADR-003.md",
        "+++\ntitle = \"New\"\nstatus = \"proposed\"\ndate = 2026-07-01\n+++\nWhy.\n",
    );
    let page = render(&load(&repo.0).adrs);
    for part in [
        "## Waiting for a decision (1)\n\n| ID | Decision | Date | Amended | Status |\n|---|---|---|---|---|\n\
         | [ADR-003](../registry/adr/ADR-003.md) | New | 2026-07-01 | — | proposed |\n",
        "| Use Faust | 2026-05-01 | 2026-06-01 (proposed) | accepted · see ADR-002 |\n",
        "## Rejected or superseded (1)",
        "| 2026-06-01 | superseded by ADR-002 · see ADR-002 |\n",
    ] {
        assert!(page.contains(part), "{part}\nnot in\n{page}");
    }
}

#[test]
fn two_decisions_cant_replace_each_other() {
    let repo = Repo::new("cycle");
    for (file, other) in [("ADR-001.md", "ADR-002"), ("ADR-002.md", "ADR-001")] {
        let by = format!("\"superseded\"\nsuperseded_by = [\"{other}\"]");
        repo.write(file, &GOOD.replace("\"accepted\"", &by));
    }
    let problems = repo.problems();
    assert!(
        problems.contains("ADR-002.md: superseded_by names \"ADR-001\""),
        "{problems}"
    );
}
