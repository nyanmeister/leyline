// Pasted images go into the graph's assets folder, which Logseq reads too
// (asked 2026-10-26: "the way original Logseq handles it, with the assets
// folder, which we can reuse here for cross-compatibility"), named by their
// bytes: assets/<stem>_<sha256 hex>.<ext>, the Fediverse shape, so the same
// image pasted twice, or on two machines, is one file (asked the same night:
// "makes a new image each paste ... use a hash as the internal name").
#pragma once
#include <QString>
class QMimeData;

struct PastedImages {
    QString markdown;  // one ![alt](../assets/<file>) per image, newline-separated; empty = nothing stored
    QString error;     // why, when markdown is empty
};

// Clipboard contents this can store: PNG bytes, a decoded image, or local image files.
bool hasPastableImage(const QMimeData *mime);
// Stores them under <root>/assets (created when missing) and returns the Markdown to
// insert. PNG bytes are written as copied, no decode and re-encode; a file already
// there under the bytes' own name is reused, not rewritten. A browser copy carries
// the image's origin in its text/html; that URL is kept as the link title.
PastedImages storePastedImages(const QString &root, const QMimeData *mime);

// A single remote http(s) image URL on the clipboard ("Copy image address"), when there
// is no pastable image *data*: the URL whose path ends in a known image suffix, else
// empty. Whether to download it is the caller's choice (the "Fetch remote images" option).
QString remoteImageUrl(const QMimeData *mime);
// The file extension (no dot) for an "image/..." content type: jpeg -> jpg, svg+xml ->
// svg, otherwise the subtype when it is a known image suffix; empty for a non-image type.
QString imageSuffixForContentType(const QString &contentType);
// Stores already-downloaded bytes under <root>/assets with the sha256 naming and returns
// ![](../assets/<file>); the original URL is kept by the caller as a block property, not
// here. suffix is the extension without a dot. Empty markdown + error on failure.
PastedImages storeDownloadedImage(const QString &root, const QByteArray &bytes,
                                  const QString &stem, const QString &suffix);
