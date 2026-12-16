import requests, re

def search(q):
    clean_q = q
    clean_q = re.sub(r'(?i)\(lyric(s)?(\s*video)?\)', '', clean_q)
    clean_q = re.sub(r'(?i)\(official(\s*(music|lyric)?\s*video|audio)?\)', '', clean_q)
    clean_q = re.sub(r'(?i)\[official(\s*(music|lyric)?\s*video|audio)?\]', '', clean_q)
    clean_q = re.sub(r'(?i)\(live\)', '', clean_q)
    clean_q = re.sub(r'(?i)ft\.|feat\.', '', clean_q)
    clean_q = re.sub(r'- topic', '', clean_q, flags=re.IGNORECASE)
    clean_q = clean_q.strip()
    
    url = f"https://lrclib.net/api/search?q={clean_q}"
    res = requests.get(url)
    if res.status_code == 200:
        data = res.json()
        print(f"Query: '{q}' -> Cleaned: '{clean_q}' -> Found {len(data)} results")
        if len(data) > 0:
            sl = data[0].get('syncedLyrics')
            if sl:
                print(f"  First result syncedLyrics snippet:\n{sl[:150]}")
            else:
                print("  No syncedLyrics found.")
    else:
        print(f"Query: '{q}' -> ERROR {res.status_code}")

search('John Michael Howell - Missing Piece')
