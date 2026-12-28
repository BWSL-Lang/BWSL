//! Draw a single vertex-indexed triangle and read every color and depth pixel.
use super::{parse_module, read_buffer, request_device, Result};
use serde::Deserialize;
use serde_json::{json, Value};
use std::fs;
use wgpu::util::DeviceExt;

const COLOR: wgpu::TextureFormat = wgpu::TextureFormat::Rgba32Float;
const DEPTH: wgpu::TextureFormat = wgpu::TextureFormat::Depth32Float;

#[derive(Deserialize)]
struct RenderCase {
    width: u32,
    height: u32,
    mrt: u32,
    depth: bool,
    bindings: Vec<Binding>,
}

#[derive(Deserialize)]
struct Binding {
    group: u32,
    binding: u32,
    #[serde(flatten)]
    input: Input,
}

#[derive(Deserialize)]
#[serde(tag = "kind", rename_all = "snake_case")]
enum Input {
    Buffer {
        uniform: bool,
        data: Vec<u32>,
    },
    Texture {
        width: u32,
        height: u32,
        pixels: Vec<[u8; 4]>,
    },
    Sampler,
}

enum Resource {
    Buffer(wgpu::Buffer),
    Texture(wgpu::TextureView),
    Sampler(wgpu::Sampler),
}

fn texture(
    device: &wgpu::Device,
    width: u32,
    height: u32,
    format: wgpu::TextureFormat,
    usage: wgpu::TextureUsages,
) -> wgpu::Texture {
    device.create_texture(&wgpu::TextureDescriptor {
        label: None,
        size: wgpu::Extent3d {
            width,
            height,
            depth_or_array_layers: 1,
        },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format,
        usage,
        view_formats: &[],
    })
}

fn upload(device: &wgpu::Device, queue: &wgpu::Queue, input: &Input) -> Result<Resource> {
    Ok(match input {
        Input::Buffer { uniform, data } => {
            if data.is_empty() {
                return Err("buffer cannot be empty".into());
            }
            let bytes: Vec<u8> = data.iter().flat_map(|word| word.to_le_bytes()).collect();
            Resource::Buffer(
                device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
                    label: None,
                    contents: &bytes,
                    usage: if *uniform {
                        wgpu::BufferUsages::UNIFORM
                    } else {
                        wgpu::BufferUsages::STORAGE
                    },
                }),
            )
        }
        Input::Texture {
            width,
            height,
            pixels,
        } => {
            if *width == 0
                || *height == 0
                || u64::from(*width) * u64::from(*height) != pixels.len() as u64
            {
                return Err("expected one RGBA8 pixel per texel".into());
            }
            let image = texture(
                device,
                *width,
                *height,
                wgpu::TextureFormat::Rgba8Unorm,
                wgpu::TextureUsages::COPY_DST | wgpu::TextureUsages::TEXTURE_BINDING,
            );
            queue.write_texture(
                image.as_image_copy(),
                pixels.as_flattened(),
                wgpu::TexelCopyBufferLayout {
                    bytes_per_row: Some(width * 4),
                    ..Default::default()
                },
                image.size(),
            );
            Resource::Texture(image.create_view(&Default::default()))
        }
        Input::Sampler => Resource::Sampler(device.create_sampler(&Default::default())),
    })
}

fn shader(device: &wgpu::Device, path: &str) -> Result<wgpu::ShaderModule> {
    let source = fs::read_to_string(path).map_err(|error| error.to_string())?;
    parse_module(source.as_bytes(), false).map_err(|error| format!("{path}: {error}"))?;
    Ok(device.create_shader_module(wgpu::ShaderModuleDescriptor {
        label: Some(path),
        source: wgpu::ShaderSource::Wgsl(source.into()),
    }))
}

pub(super) async fn run(vertex: &str, fragment: &str, path: &str) -> Result<Value> {
    let case: RenderCase = serde_json::from_slice(&fs::read(path).map_err(|e| e.to_string())?)
        .map_err(|error| error.to_string())?;
    let (_, device, queue, _) = request_device(false).await?;
    let limits = device.limits();
    let max = limits.max_texture_dimension_2d;
    if !(1..=max).contains(&case.width)
        || !(1..=max).contains(&case.height)
        || !(1..=limits.max_color_attachments).contains(&case.mrt)
        || case
            .bindings
            .iter()
            .any(|b| b.group >= limits.max_bind_groups)
    {
        return Err("invalid render dimensions, attachment count or bind group".into());
    }
    let vs = shader(&device, vertex)?;
    let fs = shader(&device, fragment)?;
    let targets = vec![Some(COLOR.into()); case.mrt as usize];
    let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
        label: Some("BWSL raster equivalence"),
        layout: None,
        vertex: wgpu::VertexState {
            module: &vs,
            entry_point: None,
            buffers: &[],
            compilation_options: Default::default(),
        },
        fragment: Some(wgpu::FragmentState {
            module: &fs,
            entry_point: None,
            targets: &targets,
            compilation_options: Default::default(),
        }),
        primitive: Default::default(),
        multisample: Default::default(),
        depth_stencil: case.depth.then_some(wgpu::DepthStencilState {
            format: DEPTH,
            depth_write_enabled: true,
            depth_compare: wgpu::CompareFunction::LessEqual,
            stencil: Default::default(),
            bias: Default::default(),
        }),
        multiview: None,
        cache: None,
    });
    if let Some(error) = device.pop_error_scope().await {
        return Err(error.to_string());
    }
    device.push_error_scope(wgpu::ErrorFilter::Validation);
    let inputs = case
        .bindings
        .iter()
        .map(|b| upload(&device, &queue, &b.input))
        .collect::<Result<Vec<_>>>()?;
    let group_count = case.bindings.iter().map(|b| b.group + 1).max().unwrap_or(0);
    let mut groups = Vec::new();
    for index in 0..group_count {
        let entries = case
            .bindings
            .iter()
            .zip(&inputs)
            .filter(|(b, _)| b.group == index)
            .map(|(b, input)| wgpu::BindGroupEntry {
                binding: b.binding,
                resource: match input {
                    Resource::Buffer(buffer) => buffer.as_entire_binding(),
                    Resource::Texture(view) => wgpu::BindingResource::TextureView(view),
                    Resource::Sampler(sampler) => wgpu::BindingResource::Sampler(sampler),
                },
            })
            .collect::<Vec<_>>();
        groups.push(device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: None,
            layout: &pipeline.get_bind_group_layout(index),
            entries: &entries,
        }));
    }
    let attachment = |format| {
        texture(
            &device,
            case.width,
            case.height,
            format,
            wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::COPY_SRC,
        )
    };
    let colors = (0..case.mrt).map(|_| attachment(COLOR)).collect::<Vec<_>>();
    let views = colors
        .iter()
        .map(|t| t.create_view(&Default::default()))
        .collect::<Vec<_>>();
    let depth = case.depth.then(|| attachment(DEPTH));
    let depth_view = depth.as_ref().map(|t| t.create_view(&Default::default()));
    let mut encoder = device.create_command_encoder(&Default::default());
    {
        let attachments = views
            .iter()
            .map(|view| {
                Some(wgpu::RenderPassColorAttachment {
                    view,
                    resolve_target: None,
                    depth_slice: None,
                    ops: wgpu::Operations {
                        load: wgpu::LoadOp::Clear(wgpu::Color::TRANSPARENT),
                        store: wgpu::StoreOp::Store,
                    },
                })
            })
            .collect::<Vec<_>>();
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            color_attachments: &attachments,
            depth_stencil_attachment: depth_view.as_ref().map(|view| {
                wgpu::RenderPassDepthStencilAttachment {
                    view,
                    depth_ops: Some(wgpu::Operations {
                        load: wgpu::LoadOp::Clear(1.0),
                        store: wgpu::StoreOp::Store,
                    }),
                    stencil_ops: None,
                }
            }),
            ..Default::default()
        });
        pass.set_pipeline(&pipeline);
        for (index, group) in groups.iter().enumerate() {
            pass.set_bind_group(index as u32, group, &[]);
        }
        pass.draw(0..3, 0..1);
    }
    // Read each attachment in row order, stripping WebGPU's copy alignment.
    let mut copies = Vec::new();
    for image in colors.iter().chain(depth.iter()) {
        let is_depth = image.format() == DEPTH;
        let row = case.width * if is_depth { 4 } else { 16 };
        let pitch = row.next_multiple_of(wgpu::COPY_BYTES_PER_ROW_ALIGNMENT);
        let buffer = device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size: u64::from(pitch) * u64::from(case.height),
            usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
            mapped_at_creation: false,
        });
        let mut source = image.as_image_copy();
        if is_depth {
            source.aspect = wgpu::TextureAspect::DepthOnly;
        }
        encoder.copy_texture_to_buffer(
            source,
            wgpu::TexelCopyBufferInfo {
                buffer: &buffer,
                layout: wgpu::TexelCopyBufferLayout {
                    bytes_per_row: Some(pitch),
                    ..Default::default()
                },
            },
            image.size(),
        );
        copies.push((buffer, row as usize, pitch as usize, is_depth));
    }
    queue.submit([encoder.finish()]);
    if let Some(error) = device.pop_error_scope().await {
        return Err(error.to_string());
    }
    let (mut color, mut depth) = (Vec::new(), Vec::new());
    for (buffer, row, pitch, is_depth) in copies {
        let output = if is_depth { &mut depth } else { &mut color };
        for bytes in read_buffer(&device, &buffer)?.chunks_exact(pitch) {
            let (words, _) = bytes[..row].as_chunks::<4>();
            output.extend(words.iter().copied().map(u32::from_le_bytes));
        }
    }
    Ok(json!({"color": color, "depth": depth}))
}
