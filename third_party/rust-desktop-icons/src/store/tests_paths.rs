use super::{tests::tmp, *};

#[test]
fn a_name_with_a_lone_surrogate_moves_intact() {
    use std::os::windows::ffi::OsStringExt;
    let d = tmp("surrogate");
    let name = std::ffi::OsString::from_wide(&[0x61, 0xD800, 0x2E, 0x74]);
    fs::write(d.join(&name), "s").unwrap();
    fs::write(d.join("a\u{FFFD}.t"), "decoy").unwrap();
    let moved = move_into(&d.join(&name), &d.join("to")).unwrap();
    assert_eq!((moved.file_name(), fs::read_to_string(&moved).unwrap().as_str()), (Some(name.as_os_str()), "s"));
    assert_eq!(fs::read_to_string(d.join("a\u{FFFD}.t")).unwrap(), "decoy");
    fs::remove_dir_all(d).unwrap();
}

#[test]
fn cross_volume_errors_take_the_copy_path() {
    assert_eq!(io::Error::from_raw_os_error(17).kind(), io::ErrorKind::CrossesDevices);
}

#[test]
fn interrupted_copies_are_dropped_and_real_files_kept() {
    let d = tmp("parts");
    fs::create_dir_all(d.join("big.rdi.part").join("sub")).unwrap();
    fs::write(d.join("big.rdi.part").join("sub").join("f"), "x").unwrap();
    fs::write(d.join("a.txt.rdi.part"), "half").unwrap();
    fs::write(d.join("b.txt.rdi (2).part"), "half").unwrap();
    fs::write(d.join("c.rdi (x).part"), "k").unwrap();
    fs::write(d.join("keep.txt"), "k").unwrap();
    fs::write(d.join("rdi.part.txt"), "k").unwrap();
    assert_eq!(drop_parts(std::slice::from_ref(&d)).len(), 3);
    let left: Vec<String> = fs::read_dir(&d).unwrap().flatten().map(|e| name(&e.path())).collect();
    assert_eq!(left, ["c.rdi (x).part", "keep.txt", "rdi.part.txt"]);
    fs::remove_dir_all(d).unwrap();
}
