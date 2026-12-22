// Posts a key press to a process without giving it focus (QA of "press any button" screens).
// usage: post_key <pid> <mac key code> [hold ms]   (X on the keyboard is 7: Vita3K's Cross)
import CoreGraphics
import Foundation

let a = CommandLine.arguments
guard a.count > 2, let pid = Int32(a[1]), let code = UInt16(a[2]) else { exit(1) }
let hold = a.count > 3 ? (UInt32(a[3]) ?? 150) : 150
for down in [true, false] {
    CGEvent(keyboardEventSource: nil, virtualKey: code, keyDown: down)?.postToPid(pid)
    usleep(hold * 1000)
}
