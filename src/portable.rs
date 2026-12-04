//! The two places the engine touches platform-specific std: owner-only file
//! creation and the file identity used to notice an edit. Unix behaviour is
//! exactly what it was; Windows gets the nearest equivalent.
use std::fs::{Metadata, OpenOptions};
use std::path::Path;

/// Create files readable by the owner only where the platform has modes.
/// Windows files inherit the directory's ACL instead.
pub trait OwnerOnly {
    fn owner_only(&mut self) -> &mut Self;
}
impl OwnerOnly for OpenOptions {
    #[cfg(unix)]
    fn owner_only(&mut self) -> &mut Self {
        use std::os::unix::fs::OpenOptionsExt;
        self.mode(0o600)
    }
    #[cfg(not(unix))]
    fn owner_only(&mut self) -> &mut Self {
        self
    }
}

/// (device, inode, mtime, mtime_nsec, ctime, ctime_nsec) of a file, the part of a
/// `files::Stamp` that says whether the source changed under us.
#[cfg(unix)]
pub fn identity(meta: &Metadata) -> (u64, u64, i64, i64, i64, i64) {
    use std::os::unix::fs::MetadataExt;
    (
        meta.dev(),
        meta.ino(),
        meta.mtime(),
        meta.mtime_nsec(),
        meta.ctime(),
        meta.ctime_nsec(),
    )
}
/// Windows has no stable inode in std, so identity is the path plus size and
/// times: last write where Unix has mtime, creation where Unix has ctime (a
/// rename-over keeps a new creation time, which is what ctime catches on Unix).
/// FILETIME is 100 ns units since 1601-01-01; split into Unix seconds + nanos.
#[cfg(windows)]
pub fn identity(meta: &Metadata) -> (u64, u64, i64, i64, i64, i64) {
    use std::os::windows::fs::MetadataExt;
    fn split(filetime: u64) -> (i64, i64) {
        const EPOCH_GAP_SECONDS: i64 = 11_644_473_600;
        (
            (filetime / 10_000_000) as i64 - EPOCH_GAP_SECONDS,
            ((filetime % 10_000_000) * 100) as i64,
        )
    }
    let (mtime, mtime_nsec) = split(meta.last_write_time());
    let (ctime, ctime_nsec) = split(meta.creation_time());
    (0, 0, mtime, mtime_nsec, ctime, ctime_nsec)
}

/// Make a directory entry durable after creating or renaming a file in it.
/// Unix: open the directory and fsync it. Windows: a directory cannot be
/// opened as a file (ERROR_ACCESS_DENIED), and NTFS journals directory
/// entries itself, so the file's own sync_all is all that is done.
#[cfg(unix)]
pub fn sync_directory(path: &Path) -> std::io::Result<()> {
    std::fs::File::open(path)?.sync_all()
}
#[cfg(not(unix))]
pub fn sync_directory(_path: &Path) -> std::io::Result<()> {
    Ok(())
}

/// `canonicalize` without Windows's `\\?\` verbatim prefix, so the root
/// reads like any other path in keys, errors and the shell's comparisons.
/// Unix: plain canonicalize.
pub fn canonical(path: &Path) -> std::io::Result<std::path::PathBuf> {
    let full = path.canonicalize()?;
    #[cfg(windows)]
    {
        let text = full.to_string_lossy();
        if let Some(rest) = text.strip_prefix(r"\\?\UNC\") {
            return Ok(std::path::PathBuf::from(format!(r"\\{rest}")));
        }
        if let Some(rest) = text.strip_prefix(r"\\?\") {
            if rest.as_bytes().get(1) == Some(&b':') {
                return Ok(std::path::PathBuf::from(rest));
            }
        }
    }
    Ok(full)
}
