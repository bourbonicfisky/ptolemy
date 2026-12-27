// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation
import Metal

// Each fixture of test-r500 (its second argument's directory) is one PtR2ShaderIO as the C evaluator left it,
// followed by the compute form of the program in Metal Shading Language. Every one is compiled and run on one
// invocation, and its four colour outputs, depth and kill flag are compared with the evaluator's. None of these
// programs has a texture.
guard let device = MTLCreateSystemDefaultDevice() else { exit(77) }
let directory = URL(fileURLWithPath: CommandLine.arguments[1])
let stride = 5136
let output = (32 + 256) * 4, depth = output + 32 * 4, killed = depth + 1
let names = try FileManager.default.contentsOfDirectory(atPath: directory.path)
    .filter { $0.hasSuffix(".fixture") }.sorted()
precondition(!names.isEmpty)
let queue = device.makeCommandQueue()!
for name in names {
    let fixture = try Data(contentsOf: directory.appendingPathComponent(name))
    precondition(fixture.count > stride)
    let source = String(decoding: fixture.dropFirst(stride), as: UTF8.self)
    let library = try device.makeLibrary(source: source, options: nil)
    let pipeline = try device.makeComputePipelineState(function: library.makeFunction(name: "pt_shader_test")!)
    let buffer = device.makeBuffer(length: stride, options: .storageModeShared)!
    fixture.copyBytes(to: buffer.contents().assumingMemoryBound(to: UInt8.self), count: stride)
    let floats = buffer.contents().assumingMemoryBound(to: Float.self)
    let words = buffer.contents().assumingMemoryBound(to: UInt32.self)
    let expected = (0..<16).map { floats[output + $0] }
    let expectedDepth = floats[depth], expectedKilled = words[killed]
    let writesDepth = source.contains("io.depth = ar;")
    for i in 0..<16 { floats[output + i] = .nan }
    floats[depth] = -2
    words[killed] = 7
    let command = queue.makeCommandBuffer()!
    let encoder = command.makeComputeCommandEncoder()!
    encoder.setComputePipelineState(pipeline)
    encoder.setBuffer(buffer, offset: 0, index: 0)
    var count: UInt32 = 1
    encoder.setBytes(&count, length: 4, index: 1)
    let size = MTLSize(width: 1, height: 1, depth: 1)
    encoder.dispatchThreads(size, threadsPerThreadgroup: size)
    encoder.endEncoding()
    command.commit()
    command.waitUntilCompleted()
    let actual = (0..<16).map { floats[output + $0] }
    guard command.status == .completed, actual == expected, words[killed] == expectedKilled,
          floats[depth] == (writesDepth ? expectedDepth : -2) else {
        print("FAIL \(name): Metal \(actual) depth \(floats[depth]) killed \(words[killed]), CPU \(expected)",
              "depth \(expectedDepth) killed \(expectedKilled)")
        exit(1)
    }
}
print("PASS: \(names.count) RV530 depth, target and IF/ELSE/ENDIF programs compile in Metal and match the CPU")
