import Foundation

extension Array {
    /// Stable insertion sort for small collections.
    func insertionSorted(by areInIncreasingOrder: (Element, Element) -> Bool) -> [Element] {
        var result = self
        guard result.count > 1 else { return result }
        for i in 1..<result.count {
            let key = result[i]
            var j = i
            while j > 0 && areInIncreasingOrder(key, result[j - 1]) {
                result[j] = result[j - 1]
                j -= 1
            }
            result[j] = key
        }
        return result
    }
}
