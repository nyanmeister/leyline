pub mod archive;
mod block_ops;
pub mod file_doc;
pub mod file_editor;
pub mod file_history;
pub mod files;
pub mod files_net;
pub mod inline;
pub mod lifecycle;
pub mod markdown;
pub mod page_ops;
pub mod portable;
pub mod whiteboard;

pub type Result<T> = std::result::Result<T, Box<dyn std::error::Error + Send + Sync>>;
pub fn invalid(message: impl Into<String>) -> Box<dyn std::error::Error + Send + Sync> {
    std::io::Error::other(message.into()).into()
}

#[cfg(test)]
mod durability_tests;

#[cfg(test)]
mod raw_pre_block_tests;
