// delharc_list ARCHIVE -> "path<TAB>comment" of every entry (directories end
// in '/'); delharc writes bytes outside printable ASCII as %xx.
use delharc::LhaDecodeReader;

fn main() -> std::io::Result<()> {
    let arg = std::env::args().nth(1).expect("usage: delharc_list ARCHIVE");
    let mut r = LhaDecodeReader::new(std::fs::File::open(arg)?)?;
    loop {
        let h = r.header();
        let c = h.parse_comment().map(|c| c.to_string()).unwrap_or_default();
        let dir = if h.is_directory() { "/" } else { "" };
        println!("{}{}\t{}", h.parse_pathname_to_str().trim_end_matches('/'), dir, c);
        if !r.next_file()? {
            break;
        }
    }
    Ok(())
}
