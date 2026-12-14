//! Bubbles in Motion. Render glass at twice sidebar resolution, then average
//! each four samples before encoding. See docs/themes.md for the APNG command.
use std::f32::consts::TAU;
use std::io::{self, Write};

const W: usize = 500;
const H: usize = 1500;
const FRAMES: usize = 300;
type Color = [f32; 3];
const WHITE: Color = [255.; 3];

fn mix(a: Color, b: Color, amount: f32) -> Color {
	let t = amount.clamp(0., 1.);
	std::array::from_fn(|i| a[i] + (b[i] - a[i]) * t)
}

fn bell(distance: f32) -> f32 {
	(-distance * distance).exp()
}

fn water(night: bool, time: f32) -> Vec<Color> {
	let (top, bottom, sun) = if night {
		([0., 77., 140.], [1., 28., 57.], [38., 248., 255.])
	} else {
		([45., 171., 244.], [174., 225., 255.], WHITE)
	};
	let mut pixels = Vec::with_capacity(W * H);
	for y in 0..H {
		let depth = y as f32 / H as f32;
		let water = mix(top, bottom, depth);
		let strength = (-6.5 * depth).exp();
		for x in 0..W {
			// Light fans out below the surface, with a few narrow bright shafts.
			let u = (x as f32 - 290.) / (150. + y as f32);
			let fan = u + 0.045 * (time + 2. * u).sin();
			let rays = 0.5
				+ 0.22 * (fan * 16.).cos()
				+ 0.16 * (fan * 37.).sin()
				+ 0.12 * (fan * 69. + time).sin();
			let light = (0.44 * bell(u * 1.35) + 0.82 * rays * bell(u * 1.9)) * strength;
			pixels.push(mix(water, sun, light));
		}
	}
	pixels
}

struct Bubble {
	x: f32,
	y: f32,
	r: f32,
	blur: f32,
	phase: f32,
}

impl Bubble {
	fn draw(&self, pixels: &mut [Color], night: bool, time: f32) {
		let Self {
			x,
			y,
			r,
			blur,
			phase,
		} = *self;
		let wobble = (time + phase).sin();
		let rx = r * (1. + 0.025 * wobble);
		let ry = r * (1. - 0.025 * wobble);
		let soft = blur + 0.6 / r;
		let range = r * (1.12 + 2. * soft);
		let tilt = 0.16 * (time + phase).cos();
		let glint = (0.50 + tilt, -0.58 + tilt * 0.52);
		let tint = if night {
			[0., 51., 100.]
		} else {
			[82., 177., 247.]
		};
		let edge = if night { [63., 236., 255.] } else { WHITE };
		let (warm, cool) = if night {
			([15., 252., 215.], [28., 211., 255.])
		} else {
			([255., 164., 247.], [143., 255., 250.])
		};

		for j in (y - range) as usize..H.min((y + range).ceil() as usize) {
			for i in (x - range) as usize..W.min((x + range).ceil() as usize) {
				let u = (i as f32 + 0.5 - x) / rx;
				let v = (j as f32 + 0.5 - y) / ry;
				let radial = u.hypot(v);
				let depth = 1. - radial;
				if depth < -2. * soft {
					continue;
				}

				let pixel = &mut pixels[j * W + i];
				let face = (0.5 + depth / (2. * soft)).clamp(0., 1.);
				let mut c = mix(*pixel, tint, face * (0.48 - 0.18 * v));
				// Thin-film colour follows two crescents, separate from the sharp
				// Fresnel rim and the round reflection of the overhead light.
				let arc = ((0.64 + tilt) * u + 0.76 * v).abs().min(1.).powi(4);
				let band = (depth - 0.09) / (0.091 + soft);
				let iridescence = if night {
					(u + v + 1.) * 0.5
				} else {
					0.5 + 0.5 * (6. * (v - u) + 4. * band + time + phase).sin()
				};
				let film = mix(cool, warm, iridescence);
				let film = if night {
					film
				} else {
					mix(film, [255., 255., 161.], bell((v - u) * 3. - wobble))
				};
				c = mix(c, film, (0.26 + 1.1 * arc) * bell(band) * face);
				c = mix(
					c,
					WHITE,
					(0.12 + 0.72 * arc) * bell((depth - 0.045) / (0.026 + soft)) * face,
				);
				c = mix(
					c,
					WHITE,
					0.36 * bell((v + 0.91) / 0.048) * bell((u + 0.21) * 2.7) * face,
				);
				c = mix(c, edge, 0.95 * bell(depth / (0.009 + soft)));
				let spot = (u - glint.0).hypot(v - glint.1) / (0.075 + soft);
				c = mix(c, WHITE, (bell(spot) + 0.46 * bell(spot * 0.4)) * face);
				*pixel = mix(*pixel, c, 1. / (1. + 23. * blur));
			}
		}
	}
}

// Curated centres keep the navigation area's large lens in view. The
// smaller bubbles rise behind it at different rates.
const NEAR: &[(f32, f32, f32)] = &[
	(57., 53., 24.),
	(169., 78., 31.),
	(413., 104., 42.),
	(79., 202., 55.),
	(308., 337., 164.),
	(174., 445., 57.),
	(75., 554., 64.),
	(430., 581., 43.),
	(228., 659., 42.),
	(394., 764., 85.),
	(97., 820., 57.),
	(308., 931., 37.),
	(103., 1037., 81.),
	(394., 1100., 68.),
	(62., 1190., 33.),
	(230., 1217., 48.),
	(356., 1327., 82.),
	(85., 1420., 75.),
];

fn render(night: bool, frame: usize) -> Vec<u8> {
	let t = (frame % FRAMES) as f32 / FRAMES as f32;
	let time = t * TAU;
	let mut pixels = water(night, time);
	let mut seed = if night { 121_u32 } else { 628 };
	let mut random = || {
		seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
		(seed >> 8) as f32 / 16777216.
	};
	// Distant lenses barely drift. Smaller bubbles come into focus on the way
	// up, shrinking to nothing before their paths wrap around.
	for (count, size, blur, drifting) in [
		(29, 85., 0.11, true),
		(164, 7., 0.05, false),
		(66, 23., 0.004, false),
	] {
		for _ in 0..count {
			let phase = TAU * random();
			let mut r = size * (0.28 + 0.72 * random());
			let x = W as f32 * random() + 18. * (phase + time).sin();
			let mut y = H as f32 * random();
			if drifting {
				y += 32. * (phase + time).cos();
			} else {
				let age = (t + random()).fract();
				let rise = 230. + 440. * random();
				y = y * 1.25 - H as f32 * 0.125 + rise * (0.5 - age);
				let growth = (age.min(1. - age) * 6.).min(1.);
				r *= growth * growth * (3. - 2. * growth);
				if r < 0.05 {
					continue;
				}
			}
			Bubble {
				x,
				y,
				r,
				blur,
				phase,
			}
			.draw(&mut pixels, night, time);
		}
	}
	for &(cx, cy, r) in NEAR {
		let phase = (cx + cy) * 0.054;
		let x = cx + 13. * (time + phase).sin();
		let y = cy + 22. * (time + 2. * phase).cos();
		Bubble {
			x,
			y,
			r,
			blur: 0.,
			phase,
		}
		.draw(&mut pixels, night, time);
	}
	let mut out = Vec::with_capacity(W * H);
	for y in (0..H).step_by(2) {
		let fade = ((H - 2 - y) as f32 / 300.).min(1.);
		for x in (0..W).step_by(2) {
			let i = y * W + x;
			for k in 0..3 {
				let sum = pixels[i][k] + pixels[i + 1][k] + pixels[i + W][k] + pixels[i + W + 1][k];
				out.push((sum * 0.25).round() as u8);
			}
			out.push((255. * fade).round() as u8);
		}
	}
	out
}

// APNG uses one palette across the entire loop. Per-frame quantization
// makes gradual changes in the water flash between different blues.
fn indexed(night: bool, table: &[u8], mut output: impl Write) -> io::Result<()> {
	let mut colors = table.as_chunks::<4>().0.to_vec();
	// Anchor the fade to clear even when the quantizer merges the last few rows.
	let clear = colors
		.iter()
		.enumerate()
		.min_by_key(|(_, c)| c[3])
		.unwrap()
		.0;
	colors[clear] = [0; 4];
	let mut palette = [0u8; 1024];
	for ([r, g, b, a], slot) in colors.iter().copied().zip(palette.as_chunks_mut::<4>().0) {
		slot.copy_from_slice(&u32::from_be_bytes([a, r, g, b]).to_ne_bytes());
	}
	let mut cache = std::collections::HashMap::new();
	let mut indices = Vec::with_capacity(W * H / 4);
	for frame in 0..FRAMES {
		indices.clear();
		for &key in render(night, frame).as_chunks::<4>().0 {
			let index = cache.entry(key).or_insert_with(|| {
				// At the foot, a good match in opacity matters more than
				// matching the tint of a nearly invisible pixel.
				let distance = |c: &[u8; 4]| {
					let rgb = (0..3)
						.map(|i| (i32::from(key[i]) - i32::from(c[i])).pow(2))
						.sum::<i32>();
					rgb * i32::from(key[3]) / 255 * i32::from(key[3]) / 255
						+ 2 * (i32::from(key[3]) - i32::from(c[3])).pow(2)
				};
				colors
					.iter()
					.enumerate()
					.min_by_key(|(_, c)| distance(c))
					.unwrap()
					.0 as u8
			});
			indices.push(*index);
		}
		output.write_all(&indices)?;
		output.write_all(&palette)?;
	}
	Ok(())
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
	let args: Vec<_> = std::env::args().skip(1).collect();
	if args == ["--version"] {
		println!("leyline-bubbles 1.1.0");
		return Ok(());
	}
	let usage = "usage: leyline-bubbles day|night [FRAME | --palette TABLE]";
	let (variant, options) = args.split_first().ok_or(usage)?;
	let night = match variant.as_str() {
		"day" => false,
		"night" => true,
		_ => return Err(usage.into()),
	};
	let mut output = io::stdout().lock();
	match options {
		[] => {
			for frame in 0..FRAMES {
				output.write_all(&render(night, frame))?;
			}
		}
		[frame] => output.write_all(&render(night, frame.parse()?))?,
		[flag, path] if flag == "--palette" => {
			let table = std::fs::read(path)?;
			if table.is_empty() || table.len() > 1024 || table.len() % 4 != 0 {
				return Err("expected 1 to 256 RGBA palette entries".into());
			}
			indexed(night, &table, output)?;
		}
		_ => return Err(usage.into()),
	}
	Ok(())
}
