import AVFoundation
import Foundation

@main struct Playback {
    @MainActor static func main() async {
        guard CommandLine.arguments.count == 2, let url = URL(string: CommandLine.arguments[1]) else {
            print("Pass a track URL")
            exit(2)
        }
        let player = AVPlayer(url: url)
        player.isMuted = true
        defer { player.pause() }
        player.play()
        for target in [0.0, 30.0] {
            if target > 0 {
                await player.seek(to: CMTime(seconds: target, preferredTimescale: 600),
                                  toleranceBefore: .zero, toleranceAfter: .zero)
            }
            var advanced = false
            for _ in 0..<80 {
                try? await Task.sleep(nanoseconds: 200_000_000)
                let current = player.currentTime().seconds
                if player.timeControlStatus == .playing && current > target + 1 {
                    print("Playback reached", current, "seconds")
                    advanced = true
                    break
                }
                if player.currentItem?.status == .failed { break }
            }
            if !advanced {
                print(player.currentItem?.error?.localizedDescription ?? "Playback stalled")
                exit(1)
            }
        }
    }
}
