# Island route

## Weekend plan

| Day | Departure | Destination | Time |
| :--- | :--- | :--- | ---: |
| Saturday | Ankarudden | Landsort | 09:30 |
| Sunday | Landsort | Ankarudden | 15:10 |

## Travel log

```js
const route = ["Ankarudden", "Landsort"];

function crossing(stops) {
  return stops.join(" → ");
}

console.log(crossing(route));
```
