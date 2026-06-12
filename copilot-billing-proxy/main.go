package main

import (
	"encoding/json"
	"fmt"
	"io"
	"log"
	"net/http"
	"os"
	"strconv"
	"sync"
	"time"
)

// GitHub API response
type UsageItem struct {
	Product          string  `json:"product"`
	SKU              string  `json:"sku"`
	Model            string  `json:"model"`
	UnitType         string  `json:"unitType"`
	PricePerUnit     float64 `json:"pricePerUnit"`
	GrossQuantity    float64 `json:"grossQuantity"`
	GrossAmount      float64 `json:"grossAmount"`
	DiscountQuantity float64 `json:"discountQuantity"`
	DiscountAmount   float64 `json:"discountAmount"`
	NetQuantity      float64 `json:"netQuantity"`
	NetAmount        float64 `json:"netAmount"`
}

type GitHubResponse struct {
	Organization string `json:"organization"`
	TimePeriod   struct {
		Year  int `json:"year"`
		Month int `json:"month"`
		Day   int `json:"day"`
	} `json:"timePeriod"`
	UsageItems []UsageItem `json:"usageItems"`
}

// Usage summary
type UsageSummary struct {
	Gross      float64 `json:"gross"`
	Included   float64 `json:"included"`
	Additional float64 `json:"additional"`
	Amount     float64 `json:"amount"`
}

// Slim response for ESP8266
type BillingResponse struct {
	Month   UsageSummary `json:"month"`
	Today   UsageSummary `json:"today"`
	Updated string       `json:"updated"`
}

type Cache struct {
	mu      sync.RWMutex
	data    *BillingResponse
	fetched time.Time
}

var (
	cache    = &Cache{}
	cacheTTL time.Duration
)

func parseCacheTTL() time.Duration {
	s := getEnv("CACHE_TTL", "300")
	sec, err := strconv.Atoi(s)
	if err != nil || sec <= 0 {
		return 5 * time.Minute
	}
	return time.Duration(sec) * time.Second
}

func getEnv(key, fallback string) string {
	if v := os.Getenv(key); v != "" {
		return v
	}
	return fallback
}

func buildURL(day bool) string {
	org := os.Getenv("GITHUB_ORG")
	user := os.Getenv("GITHUB_USER")
	now := time.Now()

	var base string
	switch {
	case org != "":
		base = fmt.Sprintf("https://api.github.com/organizations/%s/settings/billing/ai_credit/usage", org)
	case user != "":
		base = fmt.Sprintf("https://api.github.com/users/%s/settings/billing/ai_credit/usage", user)
	default:
		log.Fatal("either GITHUB_ORG or GITHUB_USER environment variable is required")
	}

	url := fmt.Sprintf("%s?year=%d&month=%d", base, now.Year(), int(now.Month()))
	if day {
		url += fmt.Sprintf("&day=%d", now.Day())
	}
	return url
}

func fetchUsage(url string) (*UsageSummary, error) {
	token := os.Getenv("GITHUB_TOKEN")

	req, err := http.NewRequest("GET", url, nil)
	if err != nil {
		return nil, fmt.Errorf("create request: %w", err)
	}
	req.Header.Set("Authorization", "Bearer "+token)
	req.Header.Set("Accept", "application/vnd.github+json")
	req.Header.Set("X-GitHub-Api-Version", "2022-11-28")

	client := &http.Client{Timeout: 30 * time.Second}
	resp, err := client.Do(req)
	if err != nil {
		return nil, fmt.Errorf("request failed: %w", err)
	}
	defer resp.Body.Close()

	if resp.StatusCode != http.StatusOK {
		body, _ := io.ReadAll(resp.Body)
		return nil, fmt.Errorf("GitHub API returned %d: %s", resp.StatusCode, string(body))
	}

	var ghResp GitHubResponse
	if err := json.NewDecoder(resp.Body).Decode(&ghResp); err != nil {
		return nil, fmt.Errorf("decode response: %w", err)
	}

	var gross, included, additional, amount float64
	for _, item := range ghResp.UsageItems {
		gross += item.GrossQuantity
		included += item.DiscountQuantity
		additional += item.NetQuantity
		amount += item.NetAmount
	}

	return &UsageSummary{
		Gross:      float64(int(gross*100)) / 100,
		Included:   float64(int(included*100)) / 100,
		Additional: float64(int(additional*100)) / 100,
		Amount:     float64(int(amount*100)) / 100,
	}, nil
}

func fetchAll() (*BillingResponse, error) {
	monthURL := buildURL(false)
	todayURL := buildURL(true)

	month, err := fetchUsage(monthURL)
	if err != nil {
		return nil, fmt.Errorf("fetch month: %w", err)
	}

	today, err := fetchUsage(todayURL)
	if err != nil {
		return nil, fmt.Errorf("fetch today: %w", err)
	}

	return &BillingResponse{
		Month:   *month,
		Today:   *today,
		Updated: time.Now().UTC().Format(time.RFC3339),
	}, nil
}

func getCachedData() (*BillingResponse, error) {
	cache.mu.RLock()
	if cache.data != nil && time.Since(cache.fetched) < cacheTTL {
		defer cache.mu.RUnlock()
		return cache.data, nil
	}
	cache.mu.RUnlock()

	cache.mu.Lock()
	defer cache.mu.Unlock()

	// Double-check
	if cache.data != nil && time.Since(cache.fetched) < cacheTTL {
		return cache.data, nil
	}

	data, err := fetchAll()
	if err != nil {
		if cache.data != nil {
			log.Printf("fetch failed, returning stale data: %v", err)
			return cache.data, nil
		}
		return nil, err
	}

	cache.data = data
	cache.fetched = time.Now()
	log.Printf("cache refreshed: month=%.1f/$%.2f today=%.1f/$%.2f",
		data.Month.Gross, data.Month.Amount, data.Today.Gross, data.Today.Amount)
	return data, nil
}

func handleBilling(w http.ResponseWriter, r *http.Request) {
	data, err := getCachedData()
	if err != nil {
		http.Error(w, `{"error":"`+err.Error()+`"}`, http.StatusInternalServerError)
		return
	}

	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Access-Control-Allow-Origin", "*")
	json.NewEncoder(w).Encode(data)
}

func handleHealth(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	fmt.Fprintf(w, `{"status":"ok"}`)
}

func main() {
	if os.Getenv("GITHUB_TOKEN") == "" {
		log.Fatal("GITHUB_TOKEN environment variable is required")
	}

	cacheTTL = parseCacheTTL()
	port := getEnv("PORT", "8080")

	target := os.Getenv("GITHUB_ORG")
	if target == "" {
		target = os.Getenv("GITHUB_USER")
	}
	if target == "" {
		log.Fatal("either GITHUB_ORG or GITHUB_USER environment variable is required")
	}
	log.Printf("config: target=%s, cache_ttl=%s, port=%s", target, cacheTTL, port)

	// Warm up cache on startup
	log.Println("warming up cache...")
	if _, err := getCachedData(); err != nil {
		log.Printf("warning: initial fetch failed: %v", err)
	}

	http.HandleFunc("/billing", handleBilling)
	http.HandleFunc("/health", handleHealth)

	log.Printf("server starting on :%s", port)
	if err := http.ListenAndServe(":"+port, nil); err != nil {
		log.Fatal(err)
	}
}
