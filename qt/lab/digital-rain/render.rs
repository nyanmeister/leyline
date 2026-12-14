use std::env;
use std::fs;
use std::io::{self, Write};

const WIDTH: usize = 400;
const HEIGHT: usize = 1152;
const FRAMES: usize = 150;
const CELL: usize = 20;
const COLUMNS: usize = 18;
const ROWS: usize = 54;
const SHADES: u8 = 32;
const OPACITIES: u8 = 8;

fn hash(mut value: u32) -> u32 {
	value ^= value >> 16;
	value = value.wrapping_mul(0x7feb_352d);
	value ^= value >> 15;
	value = value.wrapping_mul(0x846c_a68b);
	value ^ (value >> 16)
}

struct Stream {
	circumference: usize,
	start: usize,
	length: f32,
	light: f32,
}

impl Stream {
	fn new(column: usize, index: usize) -> Self {
		let lane = hash(0x4bb1_55e3 ^ column as u32);
		let seed = hash(lane ^ (index as u32 + 1).wrapping_mul(0x9e37_79b9));
		let circumference = 74 + lane as usize % 41;
		Self {
			circumference,
			start: (lane as usize % circumference
				+ index * circumference / 3
				+ (seed >> 9) as usize % 13)
				% circumference,
			length: 9.0 + (seed >> 18) as f32 % 14.0,
			light: 0.69 + 0.31 * (seed & 255) as f32 / 255.0,
		}
	}

	fn light_at(&self, frame: usize, row: usize) -> f32 {
		// The phase is in units of 1/FRAMES of a cell. Each train covers its
		// whole track per loop, so phase FRAMES is exactly phase 0.
		let loop_phase = self.circumference * FRAMES;
		let phase = (self.start * FRAMES + (frame % FRAMES) * self.circumference) % loop_phase;
		let distance = (phase + loop_phase - row * FRAMES) % loop_phase;
		let behind = distance as f32 / FRAMES as f32;
		let ahead = (loop_phase - distance) as f32 / FRAMES as f32;
		let tail = (1.0 - behind / self.length).clamp(0.0, 1.0).powf(1.45);
		let lead = (1.0 - behind / 2.5).max((1.0 - ahead).max(0.0).powi(2));
		(0.64 * tail + 0.36 * lead) * self.light
	}
}

fn render(atlas: &[u8], frame: usize, background: &[u8]) -> Vec<u8> {
	let mut pixels = background.to_vec();
	let count = atlas.len() / (CELL * CELL);
	for column in 0..COLUMNS {
		let x = 7 + 20 * column;
		let across = ((column as f32 - 4.0) / 9.0).clamp(0.0, 1.0);
		let lane_gain = 0.24 + 0.86 * across * across * (3.0 - 2.0 * across);
		let streams: [Stream; 3] = std::array::from_fn(|i| Stream::new(column, i));
		for row in 0..ROWS {
			let y = 1 + row * 21;
			let (trail, light) = streams
				.iter()
				.enumerate()
				.map(|(i, stream)| (i, stream.light_at(frame, row)))
				.max_by(|(_, a), (_, b)| a.total_cmp(b))
				.unwrap();
			if light <= 0.01 {
				continue;
			}
			let cell_seed = hash((column * ROWS + row) as u32 ^ (((trail + 1) as u32) << 22));
			let mut key = cell_seed as usize;
			if cell_seed % 9 == 0 {
				// A few glyphs flicker independently while their train passes.
				key = hash(cell_seed ^ (((frame + key % FRAMES) % FRAMES) / 12) as u32) as usize;
			}
			let offset = (key % count) * CELL * CELL;
			let light = light * lane_gain * (0.85 + 0.15 * (cell_seed & 255) as f32 / 255.0);
			for gy in 0..CELL {
				for gx in 0..CELL {
					let here = atlas[offset + gy * CELL + gx] as f32 / 255.0;
					let horizontal = if (1..CELL - 1).contains(&gx) {
						u16::from(atlas[offset + gy * CELL + gx - 1])
							+ u16::from(atlas[offset + gy * CELL + gx + 1])
					} else {
						0
					};
					let coverage = (here + 0.11 * f32::from(horizontal) / 255.0).min(1.0)
						* light
						* if gy % 3 == 2 { 0.85 } else { 1.0 };
					let shade = (coverage.clamp(0.0, 1.0) * f32::from(SHADES - 1)).round() as u8;
					let index = (y + gy) * WIDTH + x + gx;
					pixels[index] |= shade;
				}
			}
		}
	}
	pixels
}

fn ground() -> Vec<u8> {
	let mut image = vec![0; WIDTH * HEIGHT];
	for (y, row) in image.chunks_exact_mut(WIDTH).enumerate() {
		let alpha = ((HEIGHT - 1 - y) as f32 / 224.0).min(1.0);
		let opacity = (alpha * f32::from(OPACITIES - 1)).round() as u8;
		row.fill(opacity * SHADES);
	}
	image
}

fn palette() -> Vec<u8> {
	let mut table = Vec::with_capacity(1024);
	for opacity in 0..OPACITIES {
		for shade in 0..SHADES {
			let t = f32::from(shade) / f32::from(SHADES - 1);
			let red = (3.0 + 201.0 * t.powf(2.7)).round() as u8;
			let green = (12.0 + 243.0 * t.powf(0.90)).round() as u8;
			let blue = (7.0 + 222.0 * t.powf(1.45)).round() as u8;
			let alpha = (u16::from(opacity) * 255 / u16::from(OPACITIES - 1)) as u8;
			// FFmpeg's pal8 input is one byte per pixel followed by the 256
			// native-endian ARGB values for that frame.
			table.extend(u32::from_be_bytes([alpha, red, green, blue]).to_ne_bytes());
		}
	}
	table
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
	let args: Vec<String> = env::args().skip(1).collect();
	if args.as_slice() == ["--version"] {
		println!("leyline-digital-rain 1.0.0");
		return Ok(());
	}
	let (atlas_path, frames) = match args.as_slice() {
		[path] => (path, 0..FRAMES),
		[path, frame] => {
			let frame = frame.parse::<usize>()? % (2 * FRAMES);
			(path, frame..frame + 1)
		}
		_ => return Err("usage: leyline-digital-rain ATLAS [FRAME] > PAL8".into()),
	};
	let atlas = fs::read(atlas_path)?;
	if atlas.is_empty() || atlas.len() % (CELL * CELL) != 0 {
		return Err("expected a nonempty stream of 20 × 20 grayscale glyphs".into());
	}
	let background = ground();
	let palette = palette();
	let mut stdout = io::stdout().lock();
	for frame in frames {
		stdout.write_all(&render(&atlas, frame, &background))?;
		stdout.write_all(&palette)?;
	}
	Ok(())
}
