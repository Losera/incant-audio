//! CI only sees the exit code, so it has to say what the output says.

use std::process::Command;

#[test]
fn a_problem_fails_the_command() {
    let root = std::env::temp_dir().join(format!("forge-exit-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&root);
    for dir in ["registry/bugs", "registry/adr", "registry/claims", "docs"] {
        std::fs::create_dir_all(root.join(dir)).unwrap();
    }
    let bug = root.join("registry/bugs/PF-001.toml");
    let good = "title = \"Knobs jump\"\nseverity = \"high\"\nstatus = \"open\"\n\
        lane = \"S1 Backend\"\nwhere = \"`a.cpp:1`\"\nfound = 2026-07-21\n";
    std::fs::write(&bug, good).unwrap();
    std::fs::write(
        root.join("registry/adr/ADR-001.md"),
        "+++\ntitle = \"Use Faust\"\nstatus = \"accepted\"\ndate = 2026-04-28\n+++\n\nWhy.\n",
    )
    .unwrap();
    std::fs::write(
        root.join("registry/claims/sound.md"),
        "+++\nclaim = \"It makes sound\"\nstate = \"works\"\nchecked = 2026-01-02\n+++\n\nHeard it.\n",
    )
    .unwrap();
    let step = "[[next]]\ntitle = \"One\"\ntext = \"Do it.\"\nevidence = true\n";
    let next = root.join("registry/next.toml");
    let steps = format!("reviewed = 2026-11-18\n{}", step.repeat(3));
    std::fs::write(&next, &steps).unwrap();
    let run = |command: &str| {
        let out = Command::new(env!("CARGO_BIN_EXE_forge"))
            .args([command, "--root"])
            .arg(&root)
            .output()
            .unwrap();
        let said = String::from_utf8([out.stdout, out.stderr].concat()).unwrap();
        (out.status.code(), said)
    };
    let code = |command: &str| run(command).0;
    assert_eq!(code("check"), Some(1), "no page yet");
    assert_eq!(code("render"), Some(0));
    assert_eq!(code("check"), Some(0));
    std::fs::write(&bug, good.replace("high", "huge")).unwrap();
    assert_eq!(code("check"), Some(1), "a bad record");
    assert_eq!(code("render"), Some(1), "a bad record");
    std::fs::write(&bug, good.replace("found = 2026", "found = 9998")).unwrap();
    assert!(run("check").1.contains("found is in the future"));
    std::fs::write(&bug, good).unwrap();
    assert_eq!(code("check"), Some(0));
    std::fs::write(&next, steps.replace("2026", "9998")).unwrap();
    assert!(run("check").1.contains("reviewed is in the future"));
    std::fs::remove_dir_all(&root).unwrap();
}
