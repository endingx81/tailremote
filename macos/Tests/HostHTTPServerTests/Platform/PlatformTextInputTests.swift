import CoreGraphics
import Foundation
import XCTest
@testable import TailRemote

@MainActor
final class PlatformTextInputTests: XCTestCase {
    private static func unicodeString(from event: CGEvent) -> String {
        var actualLength = 0
        var buffer = [UniChar](repeating: 0, count: 8)
        event.keyboardGetUnicodeString(
            maxStringLength: buffer.count,
            actualStringLength: &actualLength,
            unicodeString: &buffer
        )
        return String(utf16CodeUnits: buffer, count: actualLength)
    }

    func testASCIITextInjectsHardwareKeyEvents() throws {
        var events: [CGEvent] = []
        let session = PlatformInputSession(
            bounds: CGRect(x: 0, y: 0, width: 1920, height: 1080),
            postEvent: { events.append($0) }
        )
        let payload = try JSONSerialization.data(withJSONObject: ["type": "text", "text": "bB1! \t\n"])
        session.handleDirect(payload)

        XCTAssertEqual(events.count, 14)
        for index in stride(from: 0, to: events.count, by: 2) {
            XCTAssertEqual(events[index].type, .keyDown)
            XCTAssertEqual(events[index + 1].type, .keyUp)
            XCTAssertEqual(
                events[index].getIntegerValueField(.keyboardEventKeycode),
                events[index + 1].getIntegerValueField(.keyboardEventKeycode)
            )
            XCTAssertEqual(events[index].flags, events[index + 1].flags)
        }

        // 'b', 'B', '1', '!', ' ', '\t', '\n' must all use real non-zero hardware keycodes.
        XCTAssertNotEqual(events[0].getIntegerValueField(.keyboardEventKeycode), 0)
        XCTAssertFalse(events[0].flags.contains(.maskShift))
        XCTAssertNotEqual(events[2].getIntegerValueField(.keyboardEventKeycode), 0)
        XCTAssertTrue(events[2].flags.contains(.maskShift))
        XCTAssertEqual(events[8].getIntegerValueField(.keyboardEventKeycode), 0x31)
        XCTAssertEqual(events[10].getIntegerValueField(.keyboardEventKeycode), 0x30)
        XCTAssertEqual(events[12].getIntegerValueField(.keyboardEventKeycode), 0x24)
    }

    func testNonASCIIUnicodeUsesUnicodeStringEvent() throws {
        var events: [CGEvent] = []
        let session = PlatformInputSession(
            bounds: CGRect(x: 0, y: 0, width: 1920, height: 1080),
            postEvent: { events.append($0) }
        )
        let payload = try JSONSerialization.data(withJSONObject: ["type": "text", "text": "中😀"])
        session.handleDirect(payload)

        XCTAssertEqual(events.count, 4)
        XCTAssertEqual(events[0].type, .keyDown)
        XCTAssertEqual(events[0].getIntegerValueField(.keyboardEventKeycode), 0)
        XCTAssertEqual(events[0].flags, [])
        XCTAssertEqual(Self.unicodeString(from: events[0]), "中")

        XCTAssertEqual(events[2].type, .keyDown)
        XCTAssertEqual(events[2].getIntegerValueField(.keyboardEventKeycode), 0)
        XCTAssertEqual(events[2].flags, [])
        XCTAssertEqual(Self.unicodeString(from: events[2]), "😀")
    }

    func testUSANSIFallbackCoversAllPrintableASCII() {
        for value in UInt32(0x20)...UInt32(0x7E) {
            let scalar = UnicodeScalar(value)!
            let stroke = PlatformInputSession.resolveASCIITextKeyStroke(
                for: Character(scalar),
                layoutMap: [:]
            )
            XCTAssertNotNil(stroke, "Missing US ANSI mapping for ASCII 0x\(String(value, radix: 16))")
        }

        XCTAssertEqual(
            PlatformInputSession.resolveASCIITextKeyStroke(for: "a", layoutMap: [:]),
            PlatformInputSession.TextKeyStroke(keyCode: 0x00, flags: [])
        )
        XCTAssertEqual(
            PlatformInputSession.resolveASCIITextKeyStroke(for: "A", layoutMap: [:]),
            PlatformInputSession.TextKeyStroke(keyCode: 0x00, flags: .maskShift)
        )
        XCTAssertEqual(
            PlatformInputSession.resolveASCIITextKeyStroke(for: "@", layoutMap: [:]),
            PlatformInputSession.TextKeyStroke(keyCode: 0x13, flags: .maskShift)
        )
        XCTAssertEqual(
            PlatformInputSession.resolveASCIITextKeyStroke(for: "\n", layoutMap: [:]),
            PlatformInputSession.TextKeyStroke(keyCode: 0x24, flags: [])
        )
        XCTAssertEqual(
            PlatformInputSession.resolveASCIITextKeyStroke(for: "\r\n", layoutMap: [:]),
            PlatformInputSession.TextKeyStroke(keyCode: 0x24, flags: [])
        )
        XCTAssertEqual(
            PlatformInputSession.resolveASCIITextKeyStroke(for: "\t", layoutMap: [:]),
            PlatformInputSession.TextKeyStroke(keyCode: 0x30, flags: [])
        )
        XCTAssertNil(PlatformInputSession.resolveASCIITextKeyStroke(for: "\u{0007}", layoutMap: [:]))
        XCTAssertNil(PlatformInputSession.resolveASCIITextKeyStroke(for: "é", layoutMap: [:]))
        XCTAssertNil(PlatformInputSession.resolveASCIITextKeyStroke(for: "中", layoutMap: [:]))
    }

    func testLayoutMapOverridesUSANSIFallback() {
        let azertySample: [UInt16: PlatformInputSession.TextKeyStroke] = [
            UInt16(UnicodeScalar("a").value): PlatformInputSession.TextKeyStroke(keyCode: 0x0C, flags: []),
            UInt16(UnicodeScalar("q").value): PlatformInputSession.TextKeyStroke(keyCode: 0x00, flags: []),
        ]
        XCTAssertEqual(
            PlatformInputSession.resolveASCIITextKeyStroke(for: "a", layoutMap: azertySample),
            PlatformInputSession.TextKeyStroke(keyCode: 0x0C, flags: [])
        )
        XCTAssertEqual(
            PlatformInputSession.resolveASCIITextKeyStroke(for: "q", layoutMap: azertySample),
            PlatformInputSession.TextKeyStroke(keyCode: 0x00, flags: [])
        )
    }
}
