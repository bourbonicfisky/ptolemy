// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation
import Metal

// The C evaluator exports one PtR2ShaderIO followed by the generated kernel.
guard let device = MTLCreateSystemDefaultDevice() else { exit(77) }
let fixture = try Data(contentsOf: URL(fileURLWithPath: CommandLine.arguments[1]))
let stride = 5136
let output = (32 + 256) * 4
precondition(fixture.count > stride)
let source = String(decoding: fixture.dropFirst(stride), as: UTF8.self)
let library = try device.makeLibrary(source: source, options: nil)
let pipeline = try device.makeComputePipelineState(function: library.makeFunction(name: "pt_shader_test")!)
let buffer = device.makeBuffer(length: stride, options: .storageModeShared)!
fixture.copyBytes(to: buffer.contents().assumingMemoryBound(to: UInt8.self), count: stride)
let floats = buffer.contents().assumingMemoryBound(to: Float.self)
let expected = (0..<4).map { floats[output + $0] }
for i in 0..<4 { floats[output + i] = .nan }

let command = device.makeCommandQueue()!.makeCommandBuffer()!
let encoder = command.makeComputeCommandEncoder()!
encoder.setComputePipelineState(pipeline)
encoder.setBuffer(buffer, offset: 0, index: 0)
var count: UInt32 = 1
encoder.setBytes(&count, length: 4, index: 1)
let sampler = device.makeSamplerState(descriptor: MTLSamplerDescriptor())!
for unit in 0...1 {
    let width = unit == 0 ? 8 : 4
    let height = width * 2
    let desc = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rgba32Float,
        width: width, height: height, mipmapped: false)
    desc.storageMode = .shared
    let texture = device.makeTexture(descriptor: desc)!
    // Only pixel (2,2) is nonzero. Different dimensions expose a shared scale.
    var pixels = [Float](repeating: 0, count: width * height * 4)
    let offset = (2 * width + 2) * 4
    pixels.replaceSubrange(offset..<(offset + 4), with: unit == 0 ? [0.25, 0.5, 0.75, 1] : [0, 0.5, 0.5, 0])
    pixels.withUnsafeBytes {
        texture.replace(region: MTLRegionMake2D(0, 0, width, height), mipmapLevel: 0,
                        withBytes: $0.baseAddress!, bytesPerRow: width * 16)
    }
    encoder.setTexture(texture, index: unit)
    encoder.setSamplerState(sampler, index: unit)
}
let size = MTLSize(width: 1, height: 1, depth: 1)
encoder.dispatchThreads(size, threadsPerThreadgroup: size)
encoder.endEncoding()
command.commit()
command.waitUntilCompleted()
let actual = (0..<4).map { floats[output + $0] }
precondition(command.status == .completed && actual == expected)
print("PASS: RV530 desktop filter matches CPU across two texture sizes", actual)
