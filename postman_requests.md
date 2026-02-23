# ZTM Warsaw API Requests for Postman

## Base Configuration
- **Host**: `api.um.warszawa.pl`
- **Port**: `443` (HTTPS)
- **Path**: `/api/action/dbtimetable_get`
- **API Key**: `YOUR_API_KEY_HERE` (get from https://api.um.warszawa.pl/)
- **Request ID**: `e923fa0e-d96c-43f9-ae6e-60518c9f3238`

## Headers
All requests should include:
- `Cache-Control: no-cache`
- `Accept: application/json`

---

## API Utilities (Use These First!)

### 1. Get List of All Stops

Returns all stops with their IDs, names, and coordinates.

**Request ID**: `ab75c33d-3a26-4342-b36a-6e5fef0a3ac3`

```
GET https://api.um.warszawa.pl/api/action/dbtimetable_get/
  ?id=ab75c33d-3a26-4342-b36a-6e5fef0a3ac3
  &apikey=YOUR_API_KEY_HERE
```

**Returns:**
- `zespol` - Stop group ID (use as `busstopId`)
- `slupek` - Stop pole number (use as `busstopNr`)
- `nazwa_zespolu` - Stop group name
- `szer_geo` - Latitude (WGS84)
- `dlug_geo` - Longitude (WGS84)

**Updated:** Once daily

---

### 2. Get Available Lines for a Stop

Returns all line numbers available at a specific stop.

**Request ID**: `88cd555f-6f31-43ca-9de4-66c479ad5942`

```
GET https://api.um.warszawa.pl/api/action/dbtimetable_get/
  ?id=88cd555f-6f31-43ca-9de4-66c479ad5942
  &busstopId=5070
  &busstopNr=03
  &apikey=YOUR_API_KEY_HERE
```

**Parameters:**
- `busstopId` - Stop group ID from step 1 (`zespol`)
- `busstopNr` - Stop pole number from step 1 (`slupek`)

**Returns:**
- `Linia` - Line number available at this stop

**Updated:** Once daily

---

### 3. Get Departure Times

Returns departure times for a specific line at a stop.

**Request ID**: `e923fa0e-d96c-43f9-ae6e-60518c9f3238`

```
GET https://api.um.warszawa.pl/api/action/dbtimetable_get/
  ?id=e923fa0e-d96c-43f9-ae6e-60518c9f3238
  &busstopId=5070
  &busstopNr=03
  &line=20
  &apikey=YOUR_API_KEY_HERE
```

**Parameters:**
- `busstopId` - Stop group ID (`zespol`)
- `busstopNr` - Stop pole number (`slupek`)
- `line` - Line number (from step 2)

**Returns:**
- `brygada` - Brigade ID
- `kierunek` - Direction
- `trasa` - Route
- `czas` - Scheduled departure time
- `symbol_1`, `symbol_2` - Additional information

**Updated:** Once daily  
**Note:** Polish characters are UTF-8 encoded

---

## Example Requests (Hardcoded Stops)

These are example requests for specific stops used in the Arduino sketch:

## Tram Stop Requests
**Stop ID**: `2005`  
**Stop Number**: `03`

### Tram Line 24
```
GET https://api.um.warszawa.pl/api/action/dbtimetable_get/?id=e923fa0e-d96c-43f9-ae6e-60518c9f3238&busstopId=2005&busstopNr=03&line=24&apikey=YOUR_API_KEY_HERE
```

### Tram Line 26
```
GET https://api.um.warszawa.pl/api/action/dbtimetable_get/?id=e923fa0e-d96c-43f9-ae6e-60518c9f3238&busstopId=2005&busstopNr=03&line=26&apikey=YOUR_API_KEY_HERE
```

### Tram Line 22
```
GET https://api.um.warszawa.pl/api/action/dbtimetable_get/?id=e923fa0e-d96c-43f9-ae6e-60518c9f3238&busstopId=2005&busstopNr=03&line=22&apikey=YOUR_API_KEY_HERE
```

### Tram Line 3
```
GET https://api.um.warszawa.pl/api/action/dbtimetable_get/?id=e923fa0e-d96c-43f9-ae6e-60518c9f3238&busstopId=2005&busstopNr=03&line=3&apikey=YOUR_API_KEY_HERE
```

### Tram Line 6
```
GET https://api.um.warszawa.pl/api/action/dbtimetable_get/?id=e923fa0e-d96c-43f9-ae6e-60518c9f3238&busstopId=2005&busstopNr=03&line=6&apikey=YOUR_API_KEY_HERE
```

### Tram Line 9
```
GET https://api.um.warszawa.pl/api/action/dbtimetable_get/?id=e923fa0e-d96c-43f9-ae6e-60518c9f3238&busstopId=2005&busstopNr=03&line=9&apikey=YOUR_API_KEY_HERE
```

---

## Bus Stop Requests
**Stop ID**: `2413`  
**Stop Number**: `03`

### Bus Line 123
```
GET https://api.um.warszawa.pl/api/action/dbtimetable_get/?id=e923fa0e-d96c-43f9-ae6e-60518c9f3238&busstopId=2413&busstopNr=03&line=123&apikey=YOUR_API_KEY_HERE
```

### Bus Line 202
```
GET https://api.um.warszawa.pl/api/action/dbtimetable_get/?id=e923fa0e-d96c-43f9-ae6e-60518c9f3238&busstopId=2413&busstopNr=03&line=202&apikey=YOUR_API_KEY_HERE
```

### Bus Line 173
```
GET https://api.um.warszawa.pl/api/action/dbtimetable_get/?id=e923fa0e-d96c-43f9-ae6e-60518c9f3238&busstopId=2413&busstopNr=03&line=173&apikey=YOUR_API_KEY_HERE
```

---

## Postman Collection JSON

Below is a Postman Collection v2.1 format that you can import directly into Postman:
